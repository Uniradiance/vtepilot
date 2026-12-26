// Isolated guests receive a fixed chat socket and a sanitized model list.
// No model key, host network, or dsh credential store enters the namespace.
import {launch} from './models.mjs'

await launch(process.argv.slice(2), undefined, process.env.VTEPILOT_MODEL_SOCKET)
