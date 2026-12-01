import { ViewType } from '../shared/gen/tsugumi/data/view-type'
import assert from 'node:assert/strict'
import { renderToStaticMarkup } from 'react-dom/server.browser'
import { LiveView } from '../src/model/liveViews'
import { CardViewSurface } from '../src/ui/cardViews'

const never = () => new Promise<never>(() => {})
const html = (type: ViewType) => renderToStaticMarkup(
  <CardViewSurface view={new LiveView('session', 'a', 'chart', type, 0, 0, 0)}
    read={never} readBytes={never} send={async () => {}} />,
)
assert.match(html(ViewType.html), /<iframe.*title="chart"/)
assert.match(html(ViewType.unspecified), /role="alert".*unspecified/)
console.log('Card view states passed')
