// Claude Desktop talks only to programs it starts itself. This one passes its messages on to the AIMP MCP plugin.
// AIMP may start later than Claude: until then there are no tools, and Claude is told when they appear.
const url = 'http://127.0.0.1:7731/mcp';
const versions = ['2025-11-25', '2025-06-18', '2025-03-26'];
const closed = 'AIMP is not running, or the AIMP MCP plugin is not installed. Ask the user to start AIMP.';
let version = versions[0];
let waiting;

const write = message => process.stdout.write(JSON.stringify({ jsonrpc: '2.0', ...message }) + '\n');

async function post(message) {
  const headers = {
    'Content-Type': 'application/json',
    Accept: 'application/json, text/event-stream',
    'MCP-Protocol-Version': message.params?._meta?.['io.modelcontextprotocol/protocolVersion'] ?? version,
    'Mcp-Method': message.method,
  };
  if (message.method === 'tools/call') headers['Mcp-Name'] = message.params.name;
  return (await fetch(url, { method: 'POST', headers, body: JSON.stringify(message) })).json();
}

function waitForAimp() {
  waiting ??= setInterval(() => post({ jsonrpc: '2.0', id: 0, method: 'tools/list' }).then(() => {
    clearInterval(waiting);
    waiting = undefined;
    write({ method: 'notifications/tools/list_changed' });
  }, () => {}), 3000);
}

// What Claude gets while AIMP is closed.
function offline({ id, method, params }) {
  if (method === 'initialize') {
    const protocolVersion = versions.includes(params?.protocolVersion) ? params.protocolVersion : versions[0];
    return { id, result: { protocolVersion, capabilities: { tools: {} }, serverInfo: { name: 'aimp', title: 'AIMP', version: '1' }, instructions: closed } };
  }
  if (method === 'tools/list') {
    waitForAimp();
    return { id, result: { resultType: 'complete', tools: [], ttlMs: 0, cacheScope: 'private' } };
  }
  if (method === 'tools/call') return { id, result: { resultType: 'complete', content: [{ type: 'text', text: closed }], isError: true } };
  return method === 'ping' ? { id, result: {} } : { id, error: { code: -32603, message: closed } };
}

async function pass(line) {
  if (!line.trim()) return;
  const message = JSON.parse(line);
  if (message.id === undefined) return; // the plugin needs no notifications
  const answer = await post(message).catch(() => offline(message));
  if (message.method === 'initialize' && answer.result) {
    version = answer.result.protocolVersion;
    answer.result.capabilities.tools.listChanged = true;
  }
  write({ ...answer, id: message.id });
}

let rest = '';
process.stdin.setEncoding('utf8').on('data', data => {
  const lines = (rest + data).split('\n');
  rest = lines.pop();
  for (const line of lines) pass(line).catch(console.error);
}).on('end', () => process.exit());
