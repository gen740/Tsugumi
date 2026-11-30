// Use the TypeScript parser so JSX text, escapes, nested calls and labels
// passed to L through a table are read as they are in the Web app.
const ts = require(process.argv[2])
const keys = {}
for (const file of ts.sys.readDirectory('ui/web', ['.ts', '.tsx', '.js', '.jsx'],
  ['shared/gen'], ['src/**/*', 'shared/**/*'])) {
  const source = ts.createSourceFile(file, ts.sys.readFile(file), ts.ScriptTarget.Latest)
  const literals = new Set()
  function visit(node) {
    if (ts.isStringLiteralLike(node)) literals.add(node.text)
    if (ts.isJsxText(node)) literals.add(node.text.trim())
    if (ts.isTemplateExpression(node)) {
      let key = node.head.text
      node.templateSpans.forEach((span, index) => { key += `{${index}}${span.literal.text}` })
      literals.add(key)
    }
    ts.forEachChild(node, visit)
  }
  visit(source)
  keys[file] = [...literals]
}
console.log(JSON.stringify(keys))
