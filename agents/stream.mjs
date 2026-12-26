import { StringDecoder } from 'node:string_decoder'
import { searchControls } from './search.mjs'
import { sessionHistory } from './history.mjs'

export const name = 'vtepilot-stream'

function notify(method, params) {
  process.stdout.write(JSON.stringify({jsonrpc: '2.0', method, params}) + '\n')
}

const provider = 'local'
const defaultModel = process.env.VTEPILOT_MODEL
const defaultLimit = Number(process.env.VTEPILOT_MAX_TOKENS || 0)
const local = process.env.VTEPILOT_LOCAL_RELAY === '1'
const entries = process.env.VTEPILOT_CATALOG ? JSON.parse(process.env.VTEPILOT_CATALOG) :
  [{model:{id:defaultModel, contextWindow:Number(process.env.VTEPILOT_CONTEXT)}, tools:true}]
const catalog = new Map(entries.map(e => [e.model.id,e]))

function validLimit(model, limit) {
  if (!Number.isSafeInteger(limit) || limit < 0) return false
  const messages = catalog.get(model).model.contextWindow - limit
  return !limit || messages - 4096 > Math.floor(messages / 10)
}

function compactError(error) {
  const reasons = {
    busy:'请等当前回答结束后再压缩',
    changed:'会话在压缩期间发生变化，请重试',
    cancelled:'已停止压缩',
    summary:'未能生成更短的有效摘要，原对话已保留。可多聊几轮或检查模型服务后重试。',
    persistence:'压缩完成，但会话未能保存',
    commit:'压缩未能正常完成，请检查会话状态'
  }
  return reasons[error?.code] || '上下文压缩失败，请检查模型服务和 Harness 版本'
}

// The SDK owns requests. UI control notifications never enter model history.
function controls(ctx) {
  const {arm, disarm} = searchControls(ctx, notify)
  const store = ctx.get('sessionPersistence')
  const historyPage = sessionHistory(store)
  const limits = new WeakMap()
  const running = new WeakMap()
  const limitOf = agent => limits.get(agent) ?? defaultLimit
  let announced = false
  async function announce() {
    if (announced || !ctx.llm.listProviders().some(p => p.id === provider)) return
    const models = []
    for (const {model, tools} of entries) {
      const info = await ctx.llm.resolveModelInfo(provider, model.id).catch(() => null)
      if (announced) return
      if (info) models.push({id:model.id, context:model.contextWindow, tools, reasoning:info.reasoning})
    }
    const initial = models.find(m => m.id === defaultModel)
    if (!initial || announced) return
    announced = true
    notify('vtepilot/capabilities', {provider, model:defaultModel, cancel:true, search:true, history:!!store,
      rename:!!store, reasoning:initial.reasoning, models, outputLimit:local, compact:local && !!ctx.get('compaction')?.compactNow})
  }
  ctx.on('llm/adapters-updated', announce)
  void announce()

  // SDK resume selects the initialize route again. Reapply only a choice
  // recorded by this UI that is still in the current launcher's catalog.
  ctx.on('agent/created', async ({agent}) => {
    const session = agent.session
    for (let end = session.firstLiveSeq; end > 0; end -= 64) {
      const events = await session.readEvents(Math.max(0,end-64), end)
      const event = events.findLast(e => e.type === 'model/selection' || e.type === 'request/header')
      if (!event) continue
      const saved = event.type === 'model/selection' ? event.data : event.data.header.config
      if (!local || saved.provider !== provider || !catalog.has(saved.model)) break
      const {model, reasoningEffort} = saved
      const selection = {provider, model}
      if (reasoningEffort && Object.hasOwn(catalog.get(model).model.reasoningEfforts ?? {}, reasoningEffort))
        selection.reasoningEffort = reasoningEffort
      await ctx.llm.resolveCallConfig(selection)
      agent.model.select(selection)
      if (!validLimit(model, defaultLimit)) limits.set(agent, 0)
      break
    }
  })

  // Keep the SDK's per-turn context accounting in sync with the control.
  ctx.on('agent/request', async ({agent}, next) => {
    const config = {...await next()}
    const limit = limitOf(agent)
    if (limit) config.maxTokens = limit
    else delete config.maxTokens
    return config
  })
  ctx.on('llm-pi-ai/request-headers', (request, headers, next) => {
    if (local && request.provider === provider && request.purpose !== 'compaction' &&
        !limitOf(ctx.agents.get(request.sessionId))) headers.set('x-vtepilot-output', 'default')
    return next()
  })

  async function history({sequence, sessionId, offset}) {
    let page
    try {
      const agent = sessionId ? ctx.agents.get(sessionId) : undefined
      page = await historyPage(sessionId, offset, agent?.session)
      if (agent && !offset) {
        const current = agent.model.current()
        page.model = current?.model
        page.effort = current?.reasoningEffort
        page.maxTokens = limitOf(agent)
      }
    } catch { page = {error:true} }
    notify('vtepilot/history-result', {sequence, sessionId, ...page})
  }

  async function compact(agent) {
    const service = ctx.get('compaction')
    if (!local || !service?.compactNow) throw Error('当前后端不支持上下文压缩')
    const controller = new AbortController()
    running.set(agent, controller)
    try {
      const signal = AbortSignal.any([controller.signal, AbortSignal.timeout(280000)])
      const result = await service.compactNow(agent, signal)
      return {items:result?.shadowedSeqs.length ?? 0, tokens:result?.shadowedTokenCount ?? 0}
    } catch (error) {
      throw Error(controller.signal.aborted ? '已停止压缩' : compactError(error))
    } finally {
      running.delete(agent)
    }
  }

  async function control({sessionId, sequence, model, effort, maxTokens, cancel, search, title, compact:manual}) {
    const result = {sessionId, sequence}
    try {
      const agent = ctx.agents.get(sessionId)
      const current = agent?.model.current()
      if (current?.provider !== provider || !catalog.has(current.model)) throw Error('找不到当前会话')
      if (cancel === true) {
        if (running.has(agent)) running.get(agent).abort()
        else if (agent.status === 'idle') disarm(agent)
        else agent.cancel({kind: 'user'})
      } else if (agent.status !== 'idle' || running.has(agent)) {
        throw Error('请等当前回答结束')
      } else if (manual === true) {
        result.compact = await compact(agent)
      } else if (typeof title === 'string') {
        const saved = agent.ctx.get('sessionTitle').rename(agent.session, title)
        await agent.ctx.sessions.flush(agent.session)
        result.title = saved.title
      } else if (search) {
        if (search.mode === 'auto' && !catalog.get(current.model).tools) throw Error('当前模型不支持工具调用')
        await arm(agent, search, sequence)
        result.search = search.mode
      } else {
        model ??= current.model
        maxTokens ??= limitOf(agent)
        if (!catalog.has(model)) throw Error('请从可用模型中选择')
        if (!validLimit(model, maxTokens)) throw Error('请先减小或关闭输出上限')
        const selection = {provider, model}
        if (effort) selection.reasoningEffort = effort
        await ctx.llm.resolveCallConfig(selection)
        if (current.model !== model || (current.reasoningEffort ?? '') !== (effort ?? ''))
          agent.model.select(selection)
        limits.set(agent, maxTokens)
        Object.assign(result, {model, effort:effort || '', maxTokens})
      }
    } catch (e) { result.error = e.message }
    notify('vtepilot/ack', result)
  }
  const decoder = new StringDecoder('utf8')
  let pending = ''
  function data(chunk) {
    pending += typeof chunk === 'string' ? chunk : decoder.write(chunk)
    const lines = pending.split('\n')
    pending = lines.pop()
    for (const line of lines) {
      if (!line.includes('vtepilot/control') && !line.includes('vtepilot/history')) continue
      let msg
      try { msg = JSON.parse(line) } catch { continue }
      if (msg?.jsonrpc !== '2.0' || msg.id !== undefined ||
          typeof msg.params?.sessionId !== 'string' || !Number.isSafeInteger(msg.params.sequence)) continue
      if (msg.method === 'vtepilot/control') void control(msg.params)
      if (store && msg.method === 'vtepilot/history') void history(msg.params)
    }
  }
  ctx.effect(() => {
    process.stdin.on('data', data)
    return () => { process.stdin.off('data', data) }
  })
}

export function apply(ctx) {
  // Covers ordinary inference, retries and auxiliary calls such as compaction.
  // The standalone search service uses ctx.web and never needs an LLM route.
  ctx.on('llm/stream', (request, next) => {
    // dsh can summarize on the last successful route when switching to a
    // shorter context. Ordinary turns must match the current selection.
    const allowed = request.purpose === 'compaction' ? local :
      request.model === ctx.get('agents')?.get(request.sessionId)?.model.current()?.model
    if (!allowed || request.provider !== provider || !catalog.has(request.model))
      throw Error('已阻止调用配置之外的模型，请检查模型服务设置')
    return next()
  }, {prepend:true})
  ctx.inject(['sdkSessionActivation', 'agents', 'llm', 'tools', 'web', 'compaction'], controls)
  ctx.on('session/event', (session, event) => {
    if (event.type === 'compaction/start' || event.type === 'compaction/end')
      notify('vtepilot/stream', {sessionId:String(session.id), kind:'compaction', active:event.type === 'compaction/start'})
  })
  ctx.on('agent/assistant-stream', ({agent, frame}) => {
    const sessionId = String(agent.session.id)
    const send = fields => notify('vtepilot/stream', {sessionId, ...fields})

    if (frame.type === 'start') {
      send({kind: 'start'})
    } else if (frame.type === 'chunk') {
      const chunk = frame.chunk
      if (chunk.type === 'text-delta' && chunk.text)
        send({kind: 'text', text: chunk.text})
      else if (chunk.type === 'reasoning-delta' && chunk.text)
        send({kind: 'thinking', chars: [...chunk.text].length})
    }
  })
}
