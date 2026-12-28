'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const cli = require('../../apps/cli/package.json');
const mcp = require('../../apps/mcp/package.json');
const platforms = require('../../apps/cli/npm/platforms.json');
const { waitForPackages } = require('../../apps/cli/scripts/release-npm.cjs');

async function verify() {
  const [component, runId, attempt, file] = process.argv.slice(2);
  assert(component === 'cli' || component === 'mcp', 'Expected cli or mcp.');
  const result = JSON.parse(fs.readFileSync(file, 'utf8'));
  const { version } = component === 'cli' ? cli : mcp;
  const tag = version.includes('-') ? 'next' : 'latest';
  assert.equal(version, process.env.NPM_VERSION, 'Source and release versions differ.');
  assert.equal(result.runId, runId, 'Wrong publisher run.');
  assert.equal(result.attempt, attempt, 'Wrong publisher attempt.');
  assert.equal(result.sha, process.env.GITHUB_SHA, 'Wrong publisher commit.');
  assert.equal(result.ref, `refs/tags/${component}-v${version}`, 'Wrong publish ref.');
  assert.equal(result.version, version, 'Wrong package version.');
  assert.equal(result.tag, tag, 'Wrong npm dist-tag.');

  // Derive the complete package list from this checkout, never from the download.
  const names = component === 'cli'
    ? [cli.name, ...Object.values(platforms).map(({ packageName }) => packageName)]
    : [mcp.name];
  assert.deepEqual(Object.keys(result.packages).sort(), names.sort(), 'Unexpected set of published packages.');
  const packages = names.map((name) => {
    const integrity = result.packages[name];
    assert.match(integrity, /^sha512-[A-Za-z0-9+/]{86}==$/, `${name}: invalid SHA-512 integrity.`);
    return { name, version, integrity };
  });
  await waitForPackages(packages, tag);
}

verify().catch((error) => {
  console.error(`Failed to verify npm release: ${error.message}`);
  process.exitCode = 1;
});
