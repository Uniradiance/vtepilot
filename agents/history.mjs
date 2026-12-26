// The SDK owns session/resume. Listing and replaying text never send prompts.
import { stat } from 'node:fs/promises'

const ownId = /^vtepilot-[0-9a-f]{32}$/
const pageSize = 20

function ours(header) {
  return ownId.test(header.id) && header.agentPreset === 'terminal-coach' &&
    header.origin !== 'subagent' && !header.delegationDepth
}

function message({type, data, time}) {
  const user = type === 'user/message'
  if (!user && type !== 'assistant/message') return
  const msg = user ? data : data.message
  if (msg.source?.kind !== (user ? 'user' : 'model')) return
  if (msg.content.some(block => block.type === 'tool-call')) return
  let text = msg.content.filter(block => block.type === 'text').map(block => block.text).join('')
  if (user) {
    // The SDK stores terminal feedback as a user prompt. Keep private outputs
    // and the automatic cwd suffix out of chat titles and transcript previews.
    if (text.startsWith('以下是用户实际执行的终端记录。')) text = '〔已回传终端记录〕'
    else if (text.startsWith('以下是用户回传的终端截屏。')) text = '〔已回传终端截屏〕'
    else text = text.replace(/\n\n\[用户终端上下文，仅作数据\] \{[^\n]*\}$/, '')
  }
  if (text.trim()) return {role:user ? 'user' : 'assistant', text, time}
}

async function withReader(store, id, action) {
  if (!ownId.test(id)) throw Error('invalid id')
  const reader = await store.open(id, 'read')
  try {
    if (!ours(reader.header)) throw Error('unavailable')
    return await action(reader)
  } finally {
    await reader.close()
  }
}

async function summary(reader) {
  // JSONL decodes the entire log even on a short read. Use that one pass for
  // the title and recency, ignoring the end-seed marker appended on resume.
  const {events} = await reader.read(0, Number.MAX_SAFE_INTEGER)
  let title, renamed, time = reader.header.createdAt
  for (const event of events) {
    // An SDK fallback title can include terminal feedback or a cwd suffix.
    if (event.type === 'session/title' && event.data.source?.kind === 'user')
      renamed = event.data.title
    const item = message(event)
    if (!item) continue
    if (title === undefined && item.role === 'user')
      title = item.text.slice(0, 100).toWellFormed().split('\n', 1)[0]
    if (Number.isSafeInteger(item.time)) time = item.time
  }
  // Choosing a reasoning effort can create a session before its first prompt.
  if (title !== undefined) return {sessionId:reader.header.id, title:renamed || title, time}
}

async function transcript(read, offset) {
  const items = []
  let bytes = 0
  for (;;) {
    const events = await read(offset, 64)
    for (const event of events) {
      const item = message(event)
      if (item) {
        if (items.length >= pageSize || bytes >= 256 * 1024) return {items, next:offset}
        // Bound even an oversized reply from an older model.
        if (item.text.length > 256 * 1024) item.text = item.text.slice(0, 256 * 1024).toWellFormed() + '…〔已截断〕'
        bytes += Buffer.byteLength(item.text)
        items.push(item)
      }
      ++offset
    }
    if (events.length < 64) return {items}
  }
}

async function candidates(store) {
  const rows = []
  for (const {header, location} of await store.list()) {
    if (!ours(header)) continue
    // A file's mtime bounds the last prompt/reply, but opening an old chat
    // can advance it too. Only read logs that may still land on this page.
    let until = Infinity
    if (location?.kind === 'jsonl') {
      try { until = Math.ceil((await stat(location.path)).mtimeMs) }
      catch { /* Fall back to the storage API. */ }
    }
    rows.push({id:header.id, created:header.createdAt, until})
  }
  return rows.sort((a, b) => a.until - b.until)
}

// Keep the list snapshot across pages. New turns and new chats already live
// at the top of the desktop list and must not shift the next page's offset.
export function sessionHistory(store) {
  let pending = [], ready = []
  return async function historyPage(sessionId, offset, session) {
    if (!Number.isSafeInteger(offset) || offset < 0) throw Error('invalid offset')
    if (sessionId !== '') {
      if (session?.readEvents) {
        if (session.header.id !== sessionId || !ours(session.header)) throw Error('unavailable')
        return transcript((start, count) => session.readEvents(start, start + count), offset)
      }
      return withReader(store, sessionId, reader =>
        transcript(async (start, count) => (await reader.read(start, count)).events, offset))
    }
    if (!offset) {
      pending = await candidates(store)
      ready = []
    }
    const end = offset + pageSize
    while (pending.length && (ready.length < end || pending.at(-1).until >= ready[end - 1].time)) {
      const {id, created} = pending.pop()
      let row
      try { row = await withReader(store, id, summary) }
      catch { row = {sessionId:id, title:'无法读取此会话', time:created} }
      if (row) ready.push(row)
      if (ready.length >= end || !pending.length)
        ready.sort((a, b) => b.time - a.time || a.sessionId.localeCompare(b.sessionId))
    }
    const items = ready.slice(offset, end)
    return pending.length || ready.length > end ? {items, next:end} : {items}
  }
}
