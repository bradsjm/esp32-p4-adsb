/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
/* Packs the single-file page into the gzipped file that the firmware embeds.
 * Node standard library only. The mtime stays 0, so the same page gives the same bytes. */
const fs = require('node:fs');
const path = require('node:path');
const zlib = require('node:zlib');

// Gzip size limit in bytes (128 KiB), applied to each family bundle on its own. A larger page fails the build.
const TARGET = 128 * 1024;

/* Reads an HTML file, gzips it at the top level, and writes it to outPath. Prints the sizes and throws on a bad page. */
module.exports = function pack(htmlPath, outPath) {
  // The family directory of the output, which names the bundle in the messages.
  const family = path.basename(path.dirname(outPath));
  // The page text.
  const html = fs.readFileSync(htmlPath, 'utf8');
  // Opening and closing script tags. A mismatch means an inline "</script" would end the element early.
  const opens = (html.match(/<script\b/gi) || []).length;
  const closes = (html.match(/<\/script/gi) || []).length;
  if (opens !== closes) throw new Error('The inline script contains "</script", which would end the script element early.');
  // The compressed page. Node writes mtime 0, so the output is the same for the same input.
  const gz = zlib.gzipSync(Buffer.from(html, 'utf8'), { level: 9 });
  fs.mkdirSync(path.dirname(outPath), { recursive: true });
  fs.writeFileSync(outPath, gz);
  console.log(`${family}/${path.basename(outPath)}: raw ${html.length} bytes, gzip ${gz.length} bytes (${(gz.length / 1024).toFixed(1)} KiB, limit ${TARGET / 1024} KiB)`);
  if (gz.length > TARGET) throw new Error(`The ${family} UI bundle is ${gz.length} bytes gzip, above the ${TARGET} byte limit of the ${family} firmware.`);
};

module.exports('dist/index.html', 'dist/index.html.gz');
