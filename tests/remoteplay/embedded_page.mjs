// Portions Copyright 2026 The Hollycast Authors
import fs from 'node:fs';
import assert from 'node:assert/strict';

export function pageScripts(name, phone = false) {
  function embedded(file, tag) {
    const header = fs.readFileSync(new URL('../../core/ui/remoteplay/' + file + '.h', import.meta.url), 'utf8');
    const chunks = [...header.matchAll(new RegExp('R"' + tag + '\\(([\\s\\S]*?)\\)' + tag + '"', 'g'))];
    assert.ok(chunks.length, file);
    for (const [, content] of chunks)
      assert.ok(Buffer.byteLength(content.replace(/\r\n/g, '\n')) <= 16380, file + ' exceeds the MSVC literal limit');
    return chunks.map(match => match[1]).join('');
  }
  const page = (phone ? embedded('phone_controller_page', 'JS') : '') + embedded(name, 'HTML');
  return Array.from(page.matchAll(/<script>([\s\S]*?)<\/script>/g), match => match[1]);
}
