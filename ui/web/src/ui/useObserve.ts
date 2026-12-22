import { useEffect, useReducer } from 'react'
import type { Observable } from '../model/observable'

/** Re-renders the component whenever one of the objects changes. */
export function useObserve(...objs: (Observable | null | undefined)[]): void {
  const [, force] = useReducer((x: number) => x + 1, 0)
  useEffect(() => {
    const offs = objs.filter((o): o is Observable => !!o).map((o) => o.subscribe(force))
    return () => offs.forEach((f) => f())
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, objs)
}
