// Run against a Git checkout after staging, or against a clean source export.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { execFileSync } = require('node:child_process');
const root = path.resolve(__dirname, '..');
const read = p => fs.readFileSync(path.join(root, p), 'utf8');
function exported(relative='') {
  return fs.readdirSync(path.join(root, relative), {withFileTypes:true}).flatMap(entry => {
    if (!relative && ['.git','build','dist','out'].includes(entry.name)) return [];
    const name = path.posix.join(relative,entry.name);
    return entry.isDirectory() ? exported(name) : [name];
  });
}
const files = fs.existsSync(path.join(root,'.git'))
  ? execFileSync('git', ['ls-files','--cached','-z'], {cwd:root,encoding:'utf8'}).split('\0').filter(Boolean)
  : exported();
const tracked = new Set(files);
const seen = new Set();
const forbidden = /(^|\/)(\.env(\..*)?|adbkey.*|local\.properties|signing\.properties|VALIDATION\.md|secrets?\..*)$|\.(exe|msi|dll|sys|aab|apk|class|jar|zip|obj|res|key|jks|dpapi|p12|pfx|keystore|pem|idsig|log|pdb|dmp|bak|old)$/i;
const patterns = [
  /-----BEGIN (?:[A-Z0-9]+ )*PRIVATE KEY-----/,
  /(?:gh[pousr]_[A-Za-z0-9_]{30,}|github_pat_[A-Za-z0-9_]{50,}|AKIA[A-Z0-9]{16})/,
  /[A-Za-z]:[\\/]+Users[\\/]+[^\\/]+[\\/]|\/(?:Users|home)\/[^/]+\//i,
  /(?:localhost|127\.0\.0\.1):18765\/[^\s]*#[a-zA-Z0-9_-]{20,}/,
  /audioshare-\d+\.\d+\.\d+-win/i
];
for (const p of files) {
  assert(!seen.has(p.toLowerCase()), 'Duplicate Windows path in source');
  seen.add(p.toLowerCase());
  assert(!forbidden.test(p), 'Unexpected binary, private or generated file in source');
  assert(fs.lstatSync(path.join(root,p)).isFile(), 'Only regular files are allowed');
  if (p === 'windows/TriLink.ico') continue;
  const text = read(p);
  assert(!text.includes('\0') && !text.includes('\ufffd'), 'Unexpected binary or text encoding: '+p);
  for (const pattern of patterns) assert(!pattern.test(text), 'Review possible private content in '+p);
  if (p.endsWith('.md')) {
    for (const [,link] of text.matchAll(/\]\(([^)\s]+)\)/g)) {
      if (/^https:\/\//.test(link) || link.startsWith('#')) continue;
      const local = path.posix.normalize(path.posix.join(path.posix.dirname(p),link.split('#')[0]));
      assert(tracked.has(local), 'Missing local link in '+p+': '+link);
    }
  }
}
for (const required of ['LICENSE','README.md','README.zh-CN.md','SECURITY.md','CHANGELOG.md',
  'docs/START-HERE.txt','docs/NOTICE.md','docs/ADB.txt','windows/TriLink.ico','android/AndroidManifest.xml',
  'web/index.html','web/host.js','web/phone.html','web/phone.js','web/audio.js','web/style.css']) {
  assert(tracked.has(required), 'Missing required file: '+required);
}
const cfg = read('scripts/package.ps1');
const version = cfg.match(/\$version = '([0-9.]+)'/)[1];
const android = cfg.match(/\$androidVersion = '([0-9.]+)'/)[1];
for (const p of ['windows/Host.cpp','windows/TriLink.rc','windows/NativeUI.cpp','web/index.html']) {
  assert(read(p).includes(version), 'Release and source version mismatch: '+p);
}
assert(read('android/AndroidManifest.xml').includes('android:versionName="'+android+'"'));
const ci = read('.github/workflows/ci.yml');
assert.match(ci,/permissions:\s+contents: read/);
assert.doesNotMatch(ci,/pull_request_target|secrets\.|contents: write|persist-credentials: true/);
for (const [,ref] of ci.matchAll(/uses:\s+(\S+)/g)) assert.match(ref,/^actions\/[\w-]+@[a-f0-9]{40}$/);
console.log('PASS: public file checks, links, versions and CI policy ('+files.length+' files)');
