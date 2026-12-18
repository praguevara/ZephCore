const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const vm = require("node:vm");

test("the web command builder covers every firmware extension and uses bare examples", () => {
  const sources = path.join(__dirname, "../..");
  const read = (file) => fs.readFileSync(path.join(sources, file), "utf8");
  const firmware = read("zephcore/helpers/ZCommand.h")
    .replace(/#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA[\s\S]*?#endif/, "");
  const keys = [...firmware.matchAll(/\{"((?:mt|mc|zc)\.[^"]+)",/g)].map((match) => match[1]);
  const window = {};
  vm.runInNewContext(read("custom_builder_web/js/commands-db.js"), { window });
  const commands = Array.from(window.ZEPHTACORE_COMMANDS).filter((cmd) => /^(mt|mc|zc)\./.test(cmd.name));
  assert.deepEqual(commands.map((cmd) => cmd.name).sort(), keys.sort());
  for (const { example, name } of commands) {
    assert.ok(example === name || example.startsWith(name + " "), example);
  }
});
