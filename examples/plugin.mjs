// Minimal vtepilot/1 reference peer. No dsh imports, tools, subprocess or network.
import { createInterface } from 'node:readline'

// Search credentials and controls belong to the dsh launchers only.
if (process.env.VTEPILOT_SEARCH_KEY || process.env.VTEPILOT_SEARCH_TOKEN) throw Error('unexpected search key')
for await (const line of createInterface({input:process.stdin})) {
  const {id,method,params} = JSON.parse(line)
  if (params?.search || method === 'vtepilot/control' || method === 'vtepilot/history' || method === 'session/resume')
    throw Error('unexpected dsh control')
  let result
  if(method==='initialize') {
    if (params.protocol !== 'vtepilot/1') throw Error('unsupported protocol')
    // The optional reply limit is omitted when the user leaves it unset.
    if ('maxTokens' in params && (!Number.isSafeInteger(params.maxTokens) || params.maxTokens < 1))
      throw Error('invalid output limit')
    if ((params.maxTokens ?? 0) !== Number(process.env.VTEPILOT_MAX_TOKENS || 0))
      throw Error('inconsistent output limit')
    result = {protocol:'vtepilot/1'}
  }
  else if(method==='shutdown') break
  else if(method==='prompt') {
    const stream = fields => process.stdout.write(JSON.stringify({
      jsonrpc:'2.0', method:'vtepilot/stream', params:{sessionId:params.sessionId,...fields}
    })+'\n')
    const record = params.text.startsWith('以下是用户实际执行的终端记录。')
      ? JSON.parse(params.text.slice(params.text.indexOf('\n') + 1)) : null
    if (record && ('ssh' in record || ('remote' in record && record.remote !== true)))
      throw Error('invalid terminal origin')
    const disk = params.text.startsWith('我想看根分区')
    const text = record?.remote ? '收到远程终端记录。' : record ? '收到终端记录。'
      : disk ? '检查根分区。' : '打印当前工作目录。'
    stream({kind:'start'})
    stream({kind:'text',text})
    result = {
      text:record ? text : text+'\n\n~~~sh\n'+(disk ? 'df -h /' : 'pwd')+'\n~~~',
      complete:params.text!=='partial'
    }
  } else throw Error('unknown method')
  process.stdout.write(JSON.stringify({jsonrpc:'2.0',id,result})+'\n')
}
