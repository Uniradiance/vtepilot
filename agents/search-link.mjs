// Optional host-side relay for the two network-isolated launchers. The guest
// never supplies an origin, headers, credentials or arbitrary request bodies.
import {createServer} from 'node:http'
import {spawn} from 'node:child_process'
import {once} from 'node:events'
import {chmodSync} from 'node:fs'
import {dirname, join} from 'node:path'
import {publicQuery} from './search.mjs'

const key = process.env.VTEPILOT_SEARCH_KEY
delete process.env.VTEPILOT_SEARCH_KEY
const endpoint = process.env.VTEPILOT_SEARCH_ENDPOINT || 'https://api.deepseek.com/v1/tools/search'
if (endpoint !== 'https://api.deepseek.com/v1/tools/search' &&
    !/^http:\/\/127\.0\.0\.1:\d{1,5}\/v1\/tools\/search$/.test(endpoint))
  throw Error('搜索转发仅支持官方接口或本机 Search API')
delete process.env.VTEPILOT_SEARCH_ENDPOINT

const socket = join(dirname(process.env.VTEPILOT_MODEL_SOCKET), 'search.sock')
const server = createServer({requestTimeout:15000}, async (req, res) => {
  const fail = status => { res.writeHead(status); res.end('{}') }
  if (req.method !== 'POST' || req.url !== '/v1/tools/search') return fail(404)
  const abort = new AbortController()
  res.on('close', () => abort.abort())
  try {
    let raw = ''
    req.setEncoding('utf8')
    for await (const part of req) {
      raw += part
      if (raw.length > 4096) return fail(413)
    }
    const {query} = JSON.parse(raw)
    if (!publicQuery(query)) return fail(400)
    const response = await fetch(endpoint, {
      method:'POST', redirect:'error', signal:AbortSignal.any([abort.signal, AbortSignal.timeout(29000)]),
      headers:{'Content-Type':'application/json', Authorization:'Bearer '+key},
      body:JSON.stringify({query, count:3, need_content:false})
    })
    if (!response.ok) {
      await response.body?.cancel()
      return fail(response.status)
    }
    const data = []
    let size = 0
    for await (const part of response.body) {
      size += part.length
      if (size > 512 * 1024) return fail(502)
      data.push(part)
    }
    res.writeHead(200, {'Content-Type':'application/json'})
    res.end(Buffer.concat(data))
  } catch (error) {
    if (!res.destroyed) fail(error.name === 'TimeoutError' ? 504 : 502)
  }
})
server.listen(socket)
await once(server, 'listening')
// The parent socket directory is private. Container UIDs can differ from the host.
chmodSync(socket, 0o666)
process.env.VTEPILOT_SEARCH_SOCKET = socket
const child = spawn(process.argv[2], process.argv.slice(3), {stdio:'inherit'})
for (const signal of ['SIGINT','SIGTERM','SIGHUP']) process.on(signal, () => child.kill(signal))
child.on('exit', code => { server.close(); process.exit(code ?? 1) })
