#pragma once
#include "backend.hpp"
#include "bridge.hpp"
#include "history.hpp"
#include "services.hpp"
#include "ssh.hpp"
#include <ctime>
#include <list>
#include <set>
#include <utility>

namespace vtepilot::ui {
enum class Intent { edit, run };
enum class Sharing { manual, suggestions, all, trusted };

struct Conversation {
    // Saved rows are metadata until clicked. Reading means the SDK already
    // owns the session, so a failed transcript read can retry without reopening.
    enum Link { local, saved, reading, live, detached, syncing } link = local;

    string id = new_session_id();
    string title, draft, stamp;
    std::optional<ModelChoice> choice;
    // Only persisted SDK IDs can be resumed when switching back to a service.
    std::map<string, string> service_sessions;
    History history;
    int terminal = 0;
    bool search_enabled = false, title_changed = false;

    explicit Conversation(CommandPolicy policy = CommandPolicy::desktop) : history(policy) {
        history.auto_send = false;
    }

    bool available() const { return link == local || link == live; }
};

inline string session_time(const J& item, bool brief) {
    if (!item.isObject() || !item["time"].isInt64())
        return {};
    auto t = std::time_t(item["time"].asInt64() / 1000);
    auto current = std::time(nullptr);
    std::tm date{}, today{};
    if (!localtime_r(&t, &date) || !localtime_r(&current, &today))
        return {};
    const bool same_day = date.tm_year == today.tm_year && date.tm_yday == today.tm_yday;
    char buf[40]{};
    std::strftime(buf, sizeof buf, same_day ? "%H:%M" : brief ? "%m/%d" : "%Y-%m-%d %H:%M", &date);
    return buf;
}

struct LocalTerminal {
    // Bridge locks its entire directory. Each additional shell needs a private
    // directory which outlives its socket and pause marker.
    struct Channel {
        string path, directory;

        Channel(const string& base, bool initial) : path(base) {
            if (initial || base.empty())
                return;
            directory = fs::path(base).parent_path() / "term-XXXXXX";
            if (!mkdtemp(directory.data()))
                sys_error("无法创建终端通道");
            path = directory + "/bridge";
        }

        ~Channel() {
            if (!directory.empty())
                rmdir(directory.c_str());
        }
    } channel;

    Bridge bridge;
    string cwd, ssh, control;
    std::deque<string> paths;
    Millis path_until = 0;
    // The chat stays in the list until the command completes or disconnects.
    Conversation* owner = nullptr;
    bool at_prompt = false, staged = false, exited = false;

    explicit LocalTerminal(const string& base, bool initial = false,
                           CommandPolicy policy = CommandPolicy::desktop)
        : channel(base, initial), bridge(channel.path, policy) {}
};

// Conversations share the window's terminals and privacy controls. Each chat
// keeps its own choice of terminal, SDK id and command cards.
class Session {
    const CommandPolicy commands;

    struct Offer {
        int id;
        Intent intent;
        Millis expires;
    };

    std::optional<Offer> offer;
    int reviewing = 0;
    Millis review_until = 0;
    Sharing mode;
    bool stay_collapsed = false;
    std::deque<int> outbox;
    std::set<string> hidden;
    Conversation* opening = nullptr;
    int page_offset = 0;
    bool started = false;
    bool reconnect_current = false;
    bool saving_title = false;
    string original_draft;

    void send(const string& text, SearchMode search = SearchMode::off) {
        backend->submit(text, search);
        current().link = Conversation::live;
    }

    bool should_send(const Message& m) const {
        if (history().paused || m.posted || !chats.front().available())
            return false;
        if (mode == Sharing::trusted)
            return true;
        return !boolean(m.result, "private") && (is_snapshot(m.result) || mode == Sharing::all ||
                                                 (mode == Sharing::suggestions && m.suggested));
    }

    void deliver() {
        if (backend->status() == Status::failed)
            outbox.clear();
        // Only keep IDs of records still in the active conversation's bounded history.
        while (!outbox.empty()) {
            auto* m = history().find_record(outbox.front());
            if (!m || !should_send(*m)) {
                outbox.pop_front();
                continue;
            }
            if (!ready())
                return;
            outbox.pop_front();
            send(preview(*m));
            m->posted = true;
            return;
        }
    }

    void publish_record(const Message& m) {
        if (should_send(m)) {
            outbox.push_back(m.action);
            deliver();
        }
        display(m);
    }

    void open_failed(const string& reason) {
        if (opening->link == Conversation::reading) {
            opening->history = History(commands);
            opening->history.auto_send = false;
        }
        original_draft.clear();
        opening = nullptr;
        relist = true;
        notify(reason);
    }

    void read_messages(int offset) {
        page_offset = offset;
        if (!backend->request_history(opening->id, offset))
            open_failed("无法读取对话，请重新选择会话重试");
    }

    bool reopen(Conversation& chat, const string& draft) {
        if (loading_list || backend->status() != Status::ready) {
            notify(loading_list ? "请等会话列表加载完成" : "请先连接助手，再恢复会话");
            return false;
        }
        cancel();
        original_draft = draft;
        opening = &chat;
        relist = true;
        if (chat.link == Conversation::reading || chat.link == Conversation::syncing)
            read_messages(0);
        else if (!backend->resume_session(chat.id))
            open_failed("当前后端无法恢复会话");
        return false; // The old chat and editor stay active until the whole operation succeeds.
    }

    void opened() {
        auto* chat = std::exchange(opening, nullptr);
        const auto draft = std::exchange(original_draft, {});
        chat->link = Conversation::live;
        relist = true;
        if (chat == &current()) {
            backend->choice = chat->choice.value_or(backend->defaults());
            return;
        }
        // A shell command could have started while the storage request was in flight.
        if (activate(chat->id, editor_text ? editor_text() : draft))
            switched = true;
    }

    void accept_page(const J& page) {
        const bool valid = page.isObject() && !page.isMember("error") && page["items"].isArray() &&
                           page["items"].size() <= 20;
        const int next = number(page, "next", -1);
        if (loading_list) {
            loading_list = false;
            relist = true;
            list_failed = !valid || page["sessionId"] != "" || (page.isMember("next") && next <= list_offset);
            if (list_failed)
                return;
            for (const auto& item : page["items"]) {
                const auto id = field(item, "sessionId");
                if (!valid_session_id(id) || hidden.contains(id) ||
                    std::any_of(chats.begin(), chats.end(), [&](const auto& chat) { return chat.id == id; }))
                    continue;
                auto& chat = chats.emplace_back(commands);
                chat.id = id;
                chat.link = Conversation::saved;
                chat.title = trim(visible(field(item, "title"), false));
                if (chat.title.empty())
                    chat.title = "未命名会话";
                chat.stamp = session_time(item, true);
            }
            list_offset = next;
            return;
        }
        if (!opening || (opening->link != Conversation::reading && opening->link != Conversation::syncing))
            return;
        if (!valid || page["sessionId"] != opening->id || (page.isMember("next") && next <= page_offset))
            return open_failed("读取对话失败，请重新选择会话重试");
        if (!page_offset) {
            const auto* model = backend->find_model(field(page, "model", backend->models.front().id));
            if (!model)
                return open_failed("会话模型不可用，未切换对话");
            const auto effort = field(page, "effort", model->default_effort);
            opening->choice = ModelChoice{model->id, model->supports(effort) ? effort : model->default_effort,
                                          number(page, "maxTokens", backend->default_limit)};
            // Reconnect keeps local command cards, drafts and transcript.
            if (opening->link == Conversation::syncing)
                return opened();
        }
        for (const auto& item : page["items"]) {
            const auto role = field(item, "role");
            const auto text = field(item, "text");
            if ((role != "user" && role != "assistant") || text.empty())
                return open_failed("会话消息格式异常，未切换对话");
            opening->history.restore(role == "user" ? Message::user : Message::agent, text,
                                     session_time(item, false), settings.shell);
        }
        if (next >= 0)
            return read_messages(next);
        opened();
    }

    void save_title() {
        auto& chat = current();
        if (chat.title_changed && chat.link == Conversation::live && ready() && backend->can_rename) {
            saving_title = backend->rename_session(chat.title);
            chat.title_changed = false;
            if (!saving_title)
                notify("名称未能保存到 dsh，仅在本窗口生效");
        }
    }

    void poll_sessions() {
        if (backend->status() == Status::failed) {
            saving_title = false;
            if (opening)
                open_failed("恢复时连接中断，草稿已保留");
            if (loading_list) {
                loading_list = false;
                relist = true;
            }
            return;
        }
        if (!backend->can_history)
            return;
        if (auto title = backend->receive_title()) {
            saving_title = false;
            if (title->empty())
                notify("名称未能保存到 dsh，仅在本窗口生效");
            else {
                current().title = *title;
                relist = true;
            }
        }
        if (reconnect_current && backend->status() == Status::ready) {
            reconnect_current = false;
            if (current().link == Conversation::detached)
                reopen(current(), "");
        }
        if (auto result = backend->receive_resume(); result && opening) {
            if (!result->empty())
                open_failed(*result);
            else {
                opening->link =
                    opening->link == Conversation::detached ? Conversation::syncing : Conversation::reading;
                read_messages(0);
            }
        }
        if (auto page = backend->receive_history())
            accept_page(*page);
        save_title();
        if (!started && !opening && backend->status() == Status::ready)
            load_more();
    }

public:
    bool relist = false, switched = false, loading_list = false, list_failed = false;
    int list_offset = 0;
    std::function<string()> editor_text;
    Settings settings;
    static constexpr size_t terminal_limit = 10;
    std::map<int, LocalTerminal> terminals;
    std::list<Conversation> chats;
    std::unique_ptr<Backend> backend;
    std::function<void(const string&)> notify;
    std::function<void(const Message&)> display;

    explicit Session(Settings s, CommandPolicy policy = CommandPolicy::desktop)
        : commands(policy), mode(s.auto_send ? Sharing::suggestions : Sharing::manual),
          settings(std::move(s)), backend(make_backend(settings)) {
        terminals.try_emplace(1, settings.socket, true, commands);
        chats.emplace_front(commands);
        current().terminal = 1;
        backend->session = current().id;
    }

    Conversation& current() { return chats.front(); }

    History& history() { return current().history; }

    const History& history() const { return chats.front().history; }

    LocalTerminal& terminal() { return terminals.at(current().terminal); }

    string terminal_shell() { return terminal().ssh.empty() ? settings.shell : "bash"; }

    bool offer_path(string path) {
        auto& t = terminal();
        if (now() >= t.path_until)
            t.paths.clear();
        if (t.exited || !t.at_prompt || !t.bridge.connected() || offer || !safe_offer(path) ||
            t.paths.size() >= 32)
            return false;
        t.paths.push_back(std::move(path));
        t.path_until = now() + 2000;
        return true;
    }

    bool terminal_busy() const {
        return offer || std::any_of(terminals.begin(), terminals.end(), [&](const auto& item) {
                   return item.second.owner || history().awaiting_command(item.first);
               });
    }

    bool owns_task(const Conversation& chat) const {
        return std::any_of(terminals.begin(), terminals.end(),
                           [&](const auto& item) { return item.second.owner == &chat; });
    }

    void select_terminal(int id) {
        auto& target = terminals.at(id);
        target.paths.clear();
        cancel();
        offer.reset();
        history().choose(0);
        current().terminal = id;
        history().select_terminal(id, target.cwd);
    }

    bool can_add_terminal() const { return terminals.size() < terminal_limit; }

    int new_terminal(const string& ssh = {}) {
        if (!ssh.empty() && !ssh_target(ssh))
            throw std::runtime_error("请输入 SSH 别名或 user@host");
        if (!can_add_terminal())
            return 0;
        // Reuse the lowest free number without renumbering other running shells.
        int id = 1;
        while (terminals.contains(id))
            ++id;
        auto it = terminals.try_emplace(id, settings.socket).first;
        it->second.ssh = ssh;
        try {
            if (history().paused)
                it->second.bridge.pause(true);
        } catch (...) {
            terminals.erase(it);
            throw;
        }
        select_terminal(id);
        return id;
    }

    bool close_terminal(int id) {
        auto it = terminals.find(id);
        if (it == terminals.end() || terminals.size() == 1)
            return false;
        const int next = (it == terminals.begin() ? std::next(it) : std::prev(it))->first;
        auto* owner = it->second.owner;
        (owner ? owner->history : history()).reset(id);
        if (current().terminal == id)
            select_terminal(next);
        for (auto& chat : chats)
            if (chat.terminal == id)
                chat.terminal = next;
        terminals.erase(it);
        return true;
    }

    bool ready() const {
        return !opening && !saving_title && chats.front().available() && backend->status() == Status::ready &&
               !backend->changing;
    }

    const Conversation* restoring() const { return opening; }

    void rename(const string& title) {
        if (saving_title || opening || !current().available())
            return notify("请等当前会话就绪再重命名");
        current().title = title;
        current().title_changed = true;
        relist = true;
        // A new chat has no SDK agent until its first turn.
        save_title();
    }

    void load_more() {
        if (loading_list || opening || list_offset < 0 || !backend->request_history("", list_offset))
            return;
        started = loading_list = relist = true;
        list_failed = false;
    }

    bool activate(const string& id, const string& draft) {
        if (opening || saving_title) {
            notify(opening ? "正在恢复会话，请稍候" : "正在保存会话名称，请稍候");
            return false;
        }
        if (backend->status() == Status::busy || backend->changing.has_value() || !outbox.empty() || offer) {
            notify("请先完成当前回复、回传或待提交的命令，再切换会话");
            return false;
        }
        for (const auto& [key, t] : terminals)
            if (history().awaiting_command(key)) {
                const string title = t.ssh.empty() ? settings.shell : "SSH · " + t.ssh;
                notify("请先在 " + title + " #" + std::to_string(key) + " 中提交或取消已填入的命令");
                return false;
            }
        auto target = std::find_if(chats.begin(), chats.end(), [&](const auto& c) { return c.id == id; });
        if (!id.empty() && target == chats.end())
            return false;
        if (!id.empty() && !target->available())
            return reopen(*target, draft);
        const auto old = chats.begin();
        cancel();
        current().draft = draft;
        if (current().available())
            current().choice = backend->choice;
        const bool paused = history().paused;
        if (id.empty())
            chats.emplace_front(commands);
        else if (target != chats.begin())
            chats.splice(chats.begin(), chats, target);
        history().paused = paused;
        if (commands != CommandPolicy::desktop)
            history().auto_send = mode == Sharing::suggestions;
        select_terminal(current().terminal ? current().terminal : old->terminal);
        backend->session = current().id;
        backend->choice = current().choice.value_or(backend->defaults());
        // Drop the untouched startup page, but keep even an unsent draft.
        if (old != chats.begin() && old->link == Conversation::local && !old->history.latest() &&
            old->draft.empty() && old->title.empty() && !old->search_enabled &&
            old->choice == backend->defaults() && !owns_task(*old))
            chats.erase(old);
        return true;
    }

    bool forget_current() {
        if (owns_task(current())) {
            notify("请等本会话的终端任务结束再移除");
            return false;
        }
        const string old = current().id;
        auto candidate =
            std::find_if(std::next(chats.begin()), chats.end(), [](const auto& c) { return c.available(); });
        const string next = candidate != chats.end() ? candidate->id : "";
        if (!activate(next, ""))
            return false;
        hidden.insert(old);
        chats.remove_if([&](const auto& c) { return c.id == old; });
        return true;
    }

    Sharing sharing() const { return mode; }

    void sharing(Sharing value) {
        if (mode != value)
            outbox.clear();
        mode = value;
        if (commands != CommandPolicy::desktop)
            history().auto_send = mode == Sharing::suggestions;
        if (!can_keep_collapsed())
            stay_collapsed = false;
    }

    bool can_keep_collapsed() const {
        return !history().paused && (mode == Sharing::all || mode == Sharing::trusted);
    }

    bool keep_collapsed() const { return stay_collapsed; }

    void keep_collapsed(bool value) { stay_collapsed = value && can_keep_collapsed(); }

    bool queued(int id) const { return std::find(outbox.begin(), outbox.end(), id) != outbox.end(); }

    void apply_services(Services& services) {
        if (opening || saving_title || backend->changing || backend->status() == Status::busy ||
            !outbox.empty() || offer)
            throw std::runtime_error("请先完成或停止回复、回传和待提交的操作");
        auto next = services.resolve(services.items.at(services.active));
        const bool changed = settings.service_id != next.service_id || settings.endpoint != next.endpoint;
        auto replacement = make_backend(next);
        services.save();
        const auto previous = settings.service_id;
        const bool stored = backend->can_history && (!settings.isolated() || !settings.session_dir.empty());
        settings = std::move(next);
        cancel();
        if (changed) {
            sharing(Sharing::manual);
            if (stored)
                for (auto& chat : chats)
                    if (chat.link == Conversation::live || chat.link == Conversation::detached ||
                        chat.link == Conversation::syncing)
                        chat.service_sessions[previous] = chat.id;
        }
        reset_backend(std::move(replacement), changed);
        relist = true;
    }

    void reconnect() { reset_backend(make_backend(settings), false); }

    void reset_backend(std::unique_ptr<Backend> replacement, bool changed) {
        outbox.clear();
        const bool recover =
            !changed && backend->can_history && (!settings.isolated() || !settings.session_dir.empty());
        if (current().link == Conversation::live)
            current().choice = backend->choice;
        backend = std::move(replacement);
        opening = nullptr;
        saving_title = false;
        original_draft.clear();
        started = loading_list = list_failed = false;
        list_offset = 0;
        chats.remove_if(
            [](const auto& c) { return c.link == Conversation::saved || c.link == Conversation::reading; });
        for (auto& chat : chats) {
            chat.search_enabled = false;
            if (recover && (chat.link == Conversation::live || chat.link == Conversation::syncing))
                chat.link = Conversation::detached;
            else if (changed || (!recover && chat.link != Conversation::detached)) {
                auto saved = chat.service_sessions.extract(settings.service_id);
                chat.id = saved ? saved.mapped() : new_session_id();
                chat.choice.reset();
                chat.link = saved ? Conversation::detached : Conversation::local;
                chat.history.choose(0);
                if (chat.history.latest()) {
                    const string name = settings.service_name.empty() ? "启动配置" : settings.service_name;
                    chat.history.notice(!changed ? "后端已重连，以上记录仅保留在窗口中。"
                                        : saved  ? "已切回 " + name + "，仅恢复该服务的上下文。"
                                                 : "已切换到 " + name + "，不会自动发送先前的对话。");
                }
            }
        }
        reconnect_current = current().link == Conversation::detached;
        backend->session = current().id;
    }

    bool choose_model(const string& id) {
        if (!ready())
            return false;
        const auto* model = backend->find_model(id);
        if (!model || id == backend->choice.model)
            return false;
        if (model->context < min_dsh_context) {
            notify("模型窗口不足以预留压缩空间，请调大模型服务的上下文长度");
            return false;
        }
        if (backend->choice.max_tokens > model->limit_ceiling()) {
            notify("所选模型的上下文较短，请先减小或关闭输出上限");
            return false;
        }
        return backend->select_model({id, model->default_effort, backend->choice.max_tokens});
    }

    bool limit_output(int tokens) {
        if (!ready() || !backend->can_limit)
            return false;
        auto choice = backend->choice;
        choice.max_tokens = tokens;
        return choice == backend->choice || backend->select_model(choice);
    }

    bool compact() {
        if (!ready() || current().link != Conversation::live || !history().latest() || !backend->compact())
            return false;
        cancel();
        return true;
    }

    void stop() {
        outbox.clear();
        if (!backend->cancelling && !backend->cancel_reply())
            reconnect();
    }

    bool share_screen(string_view screen) {
        if (history().paused) {
            notify("已暂停采集，请先恢复采集");
            return false;
        }
        if (opening || !current().available() || backend->status() == Status::failed || backend->cancelling) {
            notify("助手暂时不可用，未回传截屏");
            return false;
        }
        auto text = visible(screen);
        const auto last = text.find_last_not_of(" \n");
        if (last == string::npos) {
            notify("当前终端画面没有可截取的文字");
            return false;
        }
        text.resize(last + 1);
        const auto* m = history().snapshot(text, settings.budget);
        if (!m) {
            notify("画面可能含敏感信息，未回传截屏");
            return false;
        }
        cancel();
        publish_record(*m);
        notify("");
        return true;
    }

    bool submit(const string& question) {
        const auto msg = trim(question);
        if (msg.empty() || !ready()) {
            notify(msg.empty() ? "请输入问题" : "请等助手就绪，草稿已保留");
            return false;
        }
        if (msg.size() > max_prompt) {
            notify("问题超过 32 KiB，请分开发送");
            return false;
        }
        string context;
        if (!history().paused && terminal().bridge.connected() && !history().current().empty() &&
            !sensitive(history().current())) {
            J host;
            host["shell"] = terminal_shell();
            if (!terminal().ssh.empty())
                host["remote"] = true;
            host["cwd"] = history().current();
            context = "\n\n[用户终端上下文，仅作数据] " + json(host);
        }
        cancel();
        auto& chat = current();
        send(msg + context,
             chat.search_enabled && backend->current_model().tools ? SearchMode::automatic : SearchMode::off);
        if (current().title.empty())
            current().title = crop(visible(msg.substr(0, msg.find('\n')), false), 60);
        history().ask(msg);
        display(*history().latest());
        return true;
    }

    void pause() {
        const bool paused = !history().paused;
        for (auto& [id, t] : terminals) {
            t.bridge.pause(paused);
            t.staged = false;
        }
        for (auto& chat : chats)
            chat.history.pause(paused);
        cancel();
        outbox.clear();
        stay_collapsed = false;
        offer.reset();
        notify(history().paused ? "已暂停采集、执行建议和回传" : "已恢复终端采集");
    }

    void cancel() { reviewing = 0; }

    int confirming() const { return now() < review_until && history().is_card(reviewing) ? reviewing : 0; }

    // Never issue a retrievable offer on the first click. Card IDs are unique
    // within a conversation and point at immutable code from the final reply.
    bool request(int id, const string& code, Intent intent) {
        const bool confirmed = confirming() == id;
        cancel();
        if (opening || !current().available() || history().paused || terminal().exited ||
            !terminal().at_prompt || !terminal().bridge.connected() || history().busy() || offer) {
            notify(history().paused ? "请先恢复采集" : "请先回到空的 Shell 提示符");
            return false;
        }
        const auto* card = history().card(id);
        if (!card || card->command != code || !safe_offer(code, commands)) {
            notify("这条建议已失效，请重新提问");
            return false;
        }
        history().choose(id);
        if (!history().available()) {
            history().choose(0);
            notify("请先处理终端里待执行的命令");
            return false;
        }
        if (intent == Intent::run && !confirmed) {
            history().choose(0);
            reviewing = id;
            review_until = now() + 8000;
            notify("");
            return false;
        }
        offer = Offer{id, intent, now() + 1200};
        notify("");
        return true;
    }

    string preview(const Message& m) const {
        return record_prompt(m.result, settings.budget, commands == CommandPolicy::desktop);
    }

    bool share(int id, const string& payload) {
        auto* m = history().find_record(id);
        if (!m || history().paused || m->posted || queued(id) || payload.empty() || payload != preview(*m) ||
            (commands != CommandPolicy::desktop && boolean(m->result, "private"))) {
            notify("这条记录当前无法回传");
            return false;
        }
        if (!ready()) {
            notify("助手尚未就绪，记录留在本地");
            return false;
        }
        send(payload);
        m->posted = true;
        return true;
    }

    string shell_event(const J& ev) { return shell_event(current().terminal, ev); }

    string shell_event(int id, const J& ev) {
        auto& t = terminals.at(id);
        const bool active = id == current().terminal;
        const auto kind = field(ev, "kind");
        if (commands != CommandPolicy::desktop)
            relist = true;
        if (kind == "take-path") {
            if (!active || !t.at_prompt || t.exited || offer || t.paths.empty() || now() >= t.path_until)
                return {};
            string path = std::move(t.paths.front());
            t.paths.pop_front();
            return path;
        }
        t.paths.clear();
        if (kind == "take" || kind == "take-run") {
            if (!active)
                return {};
            if (commands == CommandPolicy::sidebar)
                return kind == "take" ? history().take() : "";
            auto pending = std::exchange(offer, std::nullopt);
            if (!pending)
                return {};
            const bool run = kind == "take-run";
            if (now() >= pending->expires || !t.at_prompt || history().selected != pending->id ||
                run != (pending->intent == Intent::run) ||
                (run && (history().current().empty() || field(ev, "cwd") != history().current()))) {
                history().choose(0);
                notify("终端状态已变化，请重新确认命令");
                return {};
            }
            const auto line = history().take();
            t.staged = !run && !line.empty();
            notify(commands == CommandPolicy::dock && t.staged ? "已填入 Shell · 请核对后按回车" : "");
            return line;
        }
        if (active) {
            cancel();
            offer.reset();
        }
        t.staged = false;
        t.at_prompt = kind == "idle";
        auto& target = t.owner ? t.owner->history : history();
        if (kind == "idle") {
            t.cwd = visible(field(ev, "cwd"), false);
            target.idle(ev, id);
            t.owner = nullptr;
            if (active && &target != &history())
                history().select_terminal(id, t.cwd);
        } else if (kind == "start") {
            t.owner = &current();
            history().start(ev, id);
        } else if (kind == "disconnect") {
            t.cwd.clear();
            target.reset(id);
            t.owner = nullptr;
            if (active)
                history().select_terminal(id, "");
        } else if (kind == "record") {
            const auto* last = target.latest();
            const int previous = last ? last->action : 0;
            // The TUI only sends an unchanged, low-risk suggestion from the same directory.
            // A busy backend never queues a TUI record for a later turn.
            if (commands != CommandPolicy::desktop) {
                const int result = target.record(ev, RecordPolicy::redact, id);
                if (!target.busy(id))
                    t.owner = nullptr;
                if (result && &target == &history()) {
                    auto* record = target.find_record(result);
                    if (record && share(result, preview(*record)))
                        notify("已自动发送结果 · F3 可关闭");
                }
                return {};
            }
            const auto policy = mode == Sharing::trusted ? RecordPolicy::trusted : RecordPolicy::review;
            if (t.ssh.empty())
                target.record(ev, policy, id);
            else {
                auto remote = ev;
                remote["ssh"] = t.ssh;
                target.record(remote, policy, id);
            }
            if (!target.busy(id))
                t.owner = nullptr;
            const auto* m = target.latest();
            if (m && m->type == Message::record && m->action != previous) {
                // Never enqueue a background chat's record on the active SDK session.
                if (&target == &history())
                    publish_record(*m);
                else
                    relist = true;
            }
        }
        return {};
    }

    // A queued submission can finish one turn and start the next within the
    // same UI tick. Let the view reset its stream and timer in that case.
    bool pump() {
        for (auto& [id, t] : terminals)
            t.bridge.pump([this, id = id](const J& ev) { return shell_event(id, ev); });
        if (offer && now() >= offer->expires) {
            offer.reset();
            if (commands == CommandPolicy::desktop)
                history().choose(0);
            notify("未提交。请回到空提示符，检查 Shell 按键绑定");
        }
        const bool selecting = backend->changing.has_value();
        backend->pump();
        auto reply = backend->receive();
        // Selecting a model before the first message also creates the SDK session.
        if (selecting && !backend->changing && backend->status() == Status::ready && !reply) {
            current().link = Conversation::live;
            relist = true;
            if (!backend->current_model().tools && current().search_enabled) {
                current().search_enabled = false;
                notify("此模型不支持工具调用，已关闭本会话的联网搜索");
            }
        }
        if (auto result = backend->receive_compaction())
            notify(*result);
        poll_sessions();
        if (reply) {
            if (!reply->text.empty()) {
                history().answer(reply->text, terminal_shell(), reply->error.empty(),
                                 std::move(reply->sources));
                if (offer)
                    history().choose(offer->id);
                else if (commands == CommandPolicy::desktop)
                    history().choose(0);
                display(*history().latest());
            }
            if (!reply->error.empty()) {
                history().notice(reply->error, reply->search_notice);
                display(*history().latest());
            }
        }
        deliver();
        return reply && backend->status() == Status::busy;
    }
};
} // namespace vtepilot::ui
