// Shared by the isolated model bridge, host relay and Distrobox launcher.
import {spawn} from 'node:child_process'
import {randomUUID} from 'node:crypto'
import {once} from 'node:events'
import {chmodSync, readFileSync} from 'node:fs'
import {createServer, request as httpRequest} from 'node:http'
import {request as httpsRequest} from 'node:https'
import {join} from 'node:path'
import {parseEnv} from 'node:util'

export function catalog(defaultId, context, rows = []) {
  const entry = (id, row) => {
    const size = row?.context_length ?? row?.context_window
    const model = {id, contextWindow:Number.isSafeInteger(size) && size >= 1024 && size <= 2147483647 ? size : context}
    const capabilities = Array.isArray(row?.capabilities) ? row.capabilities : undefined
    // A "thinking" model may require reasoning on every turn.
    if (id === 'minicpm5:15b-a2.5b' || (capabilities?.includes('thinking') &&
        !/^(gpt-oss|deepseek-r1|[^:]+-tk)(:|$)/i.test(id))) {
      model.reasoningEfforts = {off:'none', medium:'medium'}
      model.compat = {supportsReasoningEffort:true, supportsDeveloperRole:false}
    }
    return {model, tools:capabilities?.includes('tools') ?? true}
  }
  // A configured ID also works with servers that have no discovery route.
  const entries = new Map()
  if (defaultId) entries.set(defaultId, entry(defaultId))
  for (const row of rows) {
    const id = row?.id
    if (typeof id !== 'string' || !/^[a-zA-Z0-9][a-zA-Z0-9._:+/@-]{0,254}$/.test(id) ||
        id === 'auto' || id === 'model-faker') continue
    if (row.installed === false || (Array.isArray(row.capabilities) &&
        !row.capabilities.includes('completion') && !row.capabilities.includes('chat'))) continue
    entries.set(id, entry(id, row))
    if (entries.size >= 128) break
  }
  return [...entries.values()]
}

function request(url, options, receive) {
  return (url.startsWith('https:') ? httpsRequest : httpRequest)(url, options, receive)
}

async function installed(endpoint, socketPath, headers, strict) {
  // FLM's filtered list avoids downloading the full catalog. Other OpenAI
  // servers can reject unknown query parameters and only implement /models.
  const routes = process.env.VTEPILOT_AUTH ? ['/models', '/models?installed=true'] :
    ['/models?installed=true', '/models']
  let error = '读取模型列表失败，请检查地址和网络'
  for (const route of routes) {
    try {
      const options = {headers, socketPath, agent:false, signal:AbortSignal.timeout(3500)}
      const response = await new Promise((resolve, reject) => {
        request(endpoint + route, options, resolve).on('error', reject).end()
      })
      if (response.statusCode !== 200) {
        response.destroy()
        error = '读取模型列表失败 · HTTP ' + response.statusCode
        if ([400,404,422].includes(response.statusCode)) continue
        break
      }
      const parts = []
      let size = 0
      for await (const part of response) {
        size += part.length
        if (size > 1024 * 1024) throw Error()
        parts.push(part)
      }
      const {data} = JSON.parse(Buffer.concat(parts))
      if (Array.isArray(data) && catalog('', 16384, data).length) return data
      error = '没有可用的对话模型'
    } catch {
      // Never print response bodies, credentials or errors containing the URL.
      break
    }
  }
  if (strict) throw Error(error + '。也可手动填写模型 ID')
  return []
}

// pi-ai fills in a model output cap even if the SDK omitted maxTokens.
// Drop it only for ordinary uncapped replies, preserving the adapter's
// context clamp for explicit limits and the separate dsh summary budget.
async function chatRelay(endpoint, entries, socketPath, headers, listenPath) {
  const path = listenPath ? '/v1' : '/' + randomUUID()
  const allowed = new Set(entries.map(e => e.model.id))
  const server = createServer(async (req, res) => {
    const fail = status => {
      if (res.headersSent) return res.destroy()
      res.writeHead(status)
      res.end('{}')
    }
    if (req.method !== 'POST' || req.url !== path + '/chat/completions') return fail(404)
    try {
      const parts = []
      let size = 0
      for await (const part of req) {
        size += part.length
        if (size > 32 * 1024 * 1024) return fail(413)
        parts.push(part)
      }
      const body = JSON.parse(Buffer.concat(parts))
      if (!allowed.has(body.model)) return fail(400)
      // The generic OpenAI adapter doesn't replay DeepSeek reasoning blocks
      // with tool results. Use its non-thinking tool path on this route.
      if (endpoint === 'https://api.deepseek.com' &&
          (body.tools?.length || body.messages?.some(m => m.role === 'tool'))) {
        body.thinking = {type:'disabled'}
        delete body.reasoning_effort
      }
      if (req.headers['x-vtepilot-output'] === 'default') {
        delete body.max_tokens
        delete body.max_completion_tokens
      }
      const options = {method:'POST', socketPath, agent:false,
        headers:{...headers, 'content-type':'application/json', accept:'text/event-stream'}}
      const upstream = request(endpoint + '/chat/completions', options, response => {
        // Never follow redirects or echo error bodies that may contain a key.
        if (response.statusCode >= 300) {
          response.destroy()
          return fail(response.statusCode < 400 ? 502 : response.statusCode)
        }
        res.writeHead(response.statusCode, {'content-type':response.headers['content-type'] || 'application/json'})
        response.on('error', () => res.destroy()).pipe(res)
      })
      res.on('close', () => upstream.destroy())
      upstream.on('error', () => fail(502))
      upstream.end(JSON.stringify(body))
    } catch { fail(400) }
  })
  server.maxConnections = 12
  if (listenPath) server.listen(listenPath)
  else server.listen(0, '127.0.0.1')
  await once(server, 'listening')
  if (listenPath) {
    chmodSync(listenPath, 0o666) // The socket directory is private to the host user.
    return 'http://127.0.0.1/v1'
  }
  return 'http://127.0.0.1:' + server.address().port + path
}

export function run([command,...args]) {
  const child = spawn(command,args,{stdio:'inherit'})
  child.on('error',e=>{ console.error(e.message); process.exit(1) })
  child.on('exit',code=>process.exit(code ?? 1))
  for (const signal of ['SIGINT','SIGTERM','SIGHUP']) process.on(signal,()=>child.kill(signal))
}

function authorization(endpoint) {
  const auth = process.env.VTEPILOT_AUTH
  if (auth === 'none') return {}
  let key = process.env.VTEPILOT_MODEL_KEY
  if (auth === 'dsh') {
    if (endpoint !== 'https://api.deepseek.com') throw Error('dsh 密钥仅用于 DeepSeek 官方 API')
    const home = process.env.VTEPILOT_DSH_HOME
    if (home && !key) {
      try { key = parseEnv(readFileSync(join(home, '.env'), 'utf8')).DEEPSEEK_API_KEY } catch {}
    }
    if (!key) throw Error('未找到 dsh 的 DeepSeek API Key，请在模型服务中填写密钥')
  }
  if (!key && (auth === 'key' || auth === 'env')) throw Error('未收到模型密钥，请检查运行环境')
  if (key && !/^[!-~]{1,4096}$/.test(key)) throw Error('请检查模型密钥格式')
  return key ? {authorization:'Bearer '+key} : {}
}

export async function launch(args, socketPath, listenPath) {
  const endpoint = process.env.VTEPILOT_ENDPOINT.replace(/\/+$/, '').replace(/^http:\/\/localhost:/, 'http://127.0.0.1:')
  const url = new URL(endpoint)
  if (!['https:', 'http:'].includes(url.protocol) || url.username || url.password || url.search || url.hash ||
      (socketPath && !/^http:\/\/127\.0\.0\.1:\d+(?:\/[^?#\\]*)?$/.test(endpoint))) throw Error('模型地址无效')
  const probe = process.env.VTEPILOT_DESKTOP === 'probe'
  let headers, rows = []
  try {
    headers = authorization(endpoint)
    if (probe || process.env.VTEPILOT_DESKTOP === '1') rows = await installed(endpoint, socketPath, headers, probe)
  } catch (error) {
    console.error(error.message)
    process.exit(1)
  }
  const entries = catalog(probe ? '' : process.env.VTEPILOT_MODEL, Number(process.env.VTEPILOT_CONTEXT), rows)
  if (probe) {
    // A settings probe ends before dsh startup. No question or session is sent.
    process.stdout.write(JSON.stringify({models:entries.map(e => e.model)})+'\n')
    return
  }
  process.env.VTEPILOT_CATALOG = JSON.stringify(entries)
  process.env.VTEPILOT_ENDPOINT = await chatRelay(endpoint, entries, socketPath, headers, listenPath)
  process.env.VTEPILOT_LOCAL_RELAY = '1'
  process.env.VTEPILOT_MODEL_KEY = 'local-only'
  delete process.env.VTEPILOT_DSH_HOME
  run(args)
}
