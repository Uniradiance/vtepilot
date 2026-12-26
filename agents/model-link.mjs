// Runs entirely inside the network namespace. Only loopback is available here.
// The host owns the destination. The terminal socket is never mounted.
import { createServer, createConnection } from 'node:net'
import { launch, run } from './models.mjs'
import { once } from 'node:events'
import { existsSync } from 'node:fs'

async function bridge(path) {
  const server = createServer(local => {
    const upstream = createConnection({path})
    const done = () => { local.destroy(); upstream.destroy() }
    local.on('error',done).on('close',done)
    upstream.on('error',done).on('close',done)
    local.pipe(upstream).pipe(local)
  })
  server.listen(0,'127.0.0.1')
  await once(server,'listening')
  return 'http://127.0.0.1:' + server.address().port
}
if (existsSync('/opt/vtepilot-search.sock')) {
  process.env.VTEPILOT_SEARCH_URL = await bridge('/opt/vtepilot-search.sock') + '/v1/tools'
  process.env.VTEPILOT_SEARCH_TOKEN = 'local-relay'
}
if (process.env.VTEPILOT_CATALOG) {
  process.env.VTEPILOT_ENDPOINT = await bridge('/opt/vtepilot-model.sock') + '/v1'
  process.env.VTEPILOT_LOCAL_RELAY = '1'
  run(process.argv.slice(2))
} else {
  await launch(process.argv.slice(2), '/opt/vtepilot-model.sock')
}
