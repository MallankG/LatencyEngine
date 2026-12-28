import { useEffect, useState } from 'react'
import { Minus, Plus } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { NativeSelect, NativeSelectOption } from '@/components/ui/native-select'
import { cn } from '@/lib/utils'
import type { Engine } from '../engine/useEngine'
import type { SimState } from '../engine/types'
import { count, parsePrice, parseShares, price } from '../format'

const types = [
  { id: 0, name: 'Limit', help: 'Trades at your price or better. What is left waits in the book.' },
  { id: 4, name: 'Market', help: 'Takes the best prices there are, right now.' },
  { id: 1, name: 'Take now, never wait (IOC)', help: 'Trades what it can at your price. The rest is cancelled.' },
  { id: 2, name: 'All or nothing (FOK)', help: 'Trades all shares at once, or none.' },
  { id: 3, name: 'Only wait (post-only)', help: 'Refused if it would trade at once.' },
]

export function Ticket({ sim, act, picked }: { sim: SimState; act: Engine['act']; picked: { price: number } | null }) {
  const [side, setSide] = useState<0 | 1>(0)
  const [type, setType] = useState(0)
  const [qty, setQty] = useState('200')
  const [at, setAt] = useState(() => {
    const best = sim.bids[0]?.[0] ?? sim.last
    return best ? (best / 10_000).toFixed(2) : ''
  })
  const [show, setShow] = useState('')
  const [wrong, setWrong] = useState('')

  useEffect(() => {
    if (picked) setAt((picked.price / 10_000).toFixed(2))
  }, [picked])

  const submit = () => {
    const n = parseShares(qty)
    const p = type === 4 ? 0 : parsePrice(at)
    const d = type === 0 && show.trim() !== '' ? parseShares(show) : 0
    if (n === null) return setWrong('Shares must be a whole number from 1 to 1,000,000.')
    if (p === null) return setWrong('The price must be in dollars and cents, like 99.95.')
    if (d === null) return setWrong('"Show only" must be a whole number, or empty.')
    setWrong('')
    act('sim_order', side, type, n, p, d)
  }
  const chosen = types.find((t) => t.id === type)!
  const nudge = (cents: number) => {
    const p = parsePrice(at)
    if (p) setAt((Math.max(100, p + cents * 100) / 10_000).toFixed(2))
  }
  const label = 'grid min-w-0 gap-1 text-sm text-muted-foreground'
  return (
    <form noValidate className="grid grid-cols-2 gap-3" onSubmit={(e) => { e.preventDefault(); submit() }}>
      <fieldset className="col-span-2 grid grid-cols-2 divide-x divide-input overflow-hidden rounded-md border border-input">
        <legend className="sr-only">Buy or sell</legend>
        {(['Buy', 'Sell'] as const).map((name, i) => (
          <label key={name} className={cn(
            'grid h-9 cursor-pointer place-items-center font-semibold transition-colors has-focus-visible:outline-2 has-focus-visible:-outline-offset-4 has-focus-visible:outline-current',
            side !== i ? 'text-muted-foreground hover:text-foreground' : i === 0 ? 'bg-[#1b64be] text-white' : 'bg-[#b92f31] text-white',
          )}>
            <input type="radio" name="side" className="sr-only" checked={side === i} onChange={() => setSide(i as 0 | 1)} />{name}
          </label>
        ))}
      </fieldset>
      <label className={cn(label, 'col-span-2 [&_[data-slot=native-select-wrapper]]:w-full')}>Type
        <NativeSelect className="text-foreground" value={type} onChange={(e) => setType(Number(e.target.value))}>
          {types.map((t) => <NativeSelectOption key={t.id} value={t.id}>{t.name}</NativeSelectOption>)}
        </NativeSelect>
      </label>
      <p className="col-span-2 -mt-1.5 text-xs text-muted-foreground">{chosen.help}</p>
      <div className={cn('grid gap-1.5', type === 4 && 'col-span-2')}>
        <label className={label}>Shares
          <Input className="num text-base text-foreground" inputMode="numeric" value={qty} onChange={(e) => setQty(e.target.value)} />
        </label>
        <div className="flex gap-1">
          {[100, 500, 1000].map((n) => <Button key={n} type="button" size="xs" variant="secondary" className="num h-7 flex-1" aria-label={`Set ${n}`} onClick={() => setQty(String(n))}>{n === 1000 ? '1k' : n}</Button>)}
        </div>
      </div>
      {type !== 4 && (
        <div className="grid gap-1.5">
          <label className={label}>Price ($)
            <Input className="num text-base text-foreground" inputMode="decimal" value={at} onChange={(e) => setAt(e.target.value)} />
          </label>
          <div className="flex gap-1">
            <Button type="button" size="xs" variant="secondary" className="h-7 flex-1" aria-label="One cent less" onClick={() => nudge(-1)}><Minus /></Button>
            <Button type="button" size="xs" variant="secondary" className="h-7 flex-1" aria-label="One cent more" onClick={() => nudge(1)}><Plus /></Button>
          </div>
        </div>
      )}
      {type === 0 && (
        <label className={cn(label, 'col-span-2')}>Show only (optional)
          <Input className="num text-foreground" inputMode="numeric" value={show} placeholder="All shares" onChange={(e) => setShow(e.target.value)} />
          <span className="text-xs">Hides the rest of a big order. Traders call this an iceberg.</span>
        </label>
      )}
      {wrong && <p className="col-span-2 text-sm font-semibold text-destructive" role="alert">{wrong}</p>}
      <Button type="submit" size="lg" disabled={sim.down || sim.full}
        className={cn('num col-span-2 text-base font-semibold text-white', side === 0 ? 'bg-[#1b64be] hover:bg-[#17579f]' : 'bg-[#b92f31] hover:bg-[#9f2527]')}>
        {side === 0 ? 'Buy' : 'Sell'} {parseShares(qty) ? count(parseShares(qty)!) : ''} {type !== 4 && parsePrice(at) ? `at ${price(parsePrice(at)!)}` : ''}
      </Button>
    </form>
  )
}
