import { useRef, useState } from 'react'
import { Rocket } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { calm, cn } from '@/lib/utils'

// Measured on Linux, see docs/BENCHMARKS.md.
const races = [
  { name: 'One order', what: 'One order, with 100,000 orders waiting in 100 stocks', ours: 42, plain: 256 },
  { name: 'A slow cancel', what: 'A slow cancel: only 1 in 100 takes longer', ours: 236, plain: 967 },
]
const LONGEST_MS = 4000

export function Race() {
  const [pick, setPick] = useState(0)
  const [running, setRunning] = useState(false)
  const bars = useRef<(HTMLDivElement | null)[]>([])
  const r = races[pick]
  const slower = Math.round((LONGEST_MS * 1e6) / r.plain / 1e6)

  const go = async () => {
    setRunning(true)
    await Promise.all([r.ours, r.plain].map((ns, i) =>
      bars.current[i]!.animate([{ transform: 'scaleX(0)' }, { transform: 'scaleX(1)' }], { duration: (LONGEST_MS * ns) / r.plain }).finished.catch(() => {})))
    setRunning(false)
  }
  return (
    <div>
      <div className="mb-4 flex flex-wrap gap-2">
        {races.map((x, i) => <Button key={x.name} size="sm" variant={pick === i ? 'secondary' : 'ghost'} aria-pressed={pick === i} disabled={running} onClick={() => setPick(i)}>{x.name}</Button>)}
      </div>
      <p className="mb-3 text-sm font-semibold">{r.what}</p>
      {([['This engine', r.ours, 'bg-primary'], ['Simple version', r.plain, 'bg-input']] as const).map(([name, ns, color], i) => (
        <div key={name} className="mb-3">
          <p className="mb-1 flex justify-between text-sm"><span>{name}</span><b className="num">{ns} ns</b></p>
          <div className="h-7 overflow-hidden rounded-md bg-muted">
            <div ref={(e) => { bars.current[i] = e }} className={cn('h-full origin-left rounded-md', color)} style={{ width: `${(100 * ns) / r.plain}%` }} />
          </div>
        </div>
      ))}
      {!calm() && <Button onClick={go} disabled={running}><Rocket />{running ? 'Racing…' : 'Race them'}</Button>}
      <p className="mt-2 text-xs text-muted-foreground">The race is slowed down about {slower} million times. A shorter bar is faster.</p>
    </div>
  )
}
