import assert from 'node:assert/strict'
import * as esbuild from 'esbuild'
import fs from 'node:fs/promises'
import path from 'node:path'
import { runInChromium } from './chromium.mjs'

export async function checkGraphInChromium(browser, web, directory) {
  const html = path.join(directory, 'graph-browser.html')
  const build = await esbuild.build({
    entryPoints: [path.join(web, 'tests/graphBrowser.ts')], outfile: path.join(directory, 'graph-browser.js'),
    bundle: true, metafile: true, logLevel: 'warning', loader: { '.md': 'text' },
  })
  for (const file of Object.keys(build.metafile.inputs)) {
    assert.doesNotMatch(file, /(?:^|\/)node_modules\/react(?:-dom)?\/|\.tsx$/, 'The workflow surface must work without React')
  }
  await fs.writeFile(html, `<!doctype html><link rel="stylesheet" href="graph-browser.css">
    <div style="position:relative;width:800px;height:560px"><div id="canvas"></div></div>
    <div class="timeline" id="timeline" style="width:800px;height:180px"></div>
    <script src="graph-browser.js"></script>`)
  assert.equal(await runInChromium(browser, html, 'globalThis.graphBrowserResult'), true)
  console.log('Chromium workflow surface: camera, sidebar, search, hover details, drafts, live and historical timelines passed')
}
