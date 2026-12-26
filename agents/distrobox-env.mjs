// Run inside Distrobox. dsh reads proxies from its own DSH_HOME, which is
// deliberately different from the one used by a regular interactive dsh.
import {readFileSync} from 'node:fs'
import {createRequire} from 'node:module'
import {join} from 'node:path'
import {parseEnv} from 'node:util'
import {launch} from './models.mjs'

function settings(home) {
  try {
    return parseEnv(readFileSync(join(home, '.env'), 'utf8'))
  } catch (error) {
    if (error.code !== 'ENOENT') console.error('无法读取 dsh 的代理配置，请检查 .env 文件')
    return {}
  }
}

// Keep the proxy and its bypass list together. Never source shell code, pass
// unrelated secrets, or let a lowercase default override an explicit setting.
const proxy = /^(?:http|https|all|no)_proxy$/i
const configured = env => Object.keys(env).some(key => proxy.test(key))
if (!configured(process.env) && !configured(settings(process.env.DSH_HOME))) {
  const shared = settings(join(process.env.HOME, '.dsh'))
  for (const [key, value] of Object.entries(shared))
    if (proxy.test(key)) process.env[key] = value
}

// Use the box's own dsh store, never the host's login or an account grant.
if (process.env.VTEPILOT_AUTH === 'dsh') {
  const home = join(process.env.HOME, '.dsh')
  let key
  try {
    const text = readFileSync(join(home, '.credentials.yaml'), 'utf8')
    // The same YAML parser used by the built Harness.
    const require = createRequire(join(process.env.VTEPILOT_HARNESS, 'packages/credentials/credentials-local/package.json'))
    const doc = require('yaml').parse(text)
    if (doc?.version === 1) key = doc.refs?.DEEPSEEK_API_KEY
  } catch (error) {
    if (error.code !== 'ENOENT') {
      console.error('无法读取容器中 dsh 保存的 API Key')
      process.exit(1)
    }
  }
  process.env.VTEPILOT_MODEL_KEY = key || process.env.DEEPSEEK_API_KEY ||
    settings(process.env.DSH_HOME).DEEPSEEK_API_KEY || settings(home).DEEPSEEK_API_KEY || ''
}
await launch(process.argv.slice(2))
