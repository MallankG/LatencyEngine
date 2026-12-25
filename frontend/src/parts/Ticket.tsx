import { useEffect, useState } from 'react'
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
  return (
    <form className="ticket" noValidate onSubmit={(e) => { e.preventDefault(); submit() }}>
      <fieldset className="switch">
        <legend className="hidden">Buy or sell</legend>
        {(['Buy', 'Sell'] as const).map((name, i) => (
          <label key={name} className={side === i ? `on ${name.toLowerCase()}` : ''}>
            <input type="radio" name="side" checked={side === i} onChange={() => setSide(i as 0 | 1)} />{name}
          </label>
        ))}
      </fieldset>
      <label className="field wide">Type
        <select value={type} onChange={(e) => setType(Number(e.target.value))}>
          {types.map((t) => <option key={t.id} value={t.id}>{t.name}</option>)}
        </select>
      </label>
      <p className="help wide">{chosen.help}</p>
      <label className="field">Shares
        <input inputMode="numeric" value={qty} onChange={(e) => setQty(e.target.value)} />
      </label>
      {type !== 4 && (
        <label className="field">Price ($)
          <input inputMode="decimal" value={at} onChange={(e) => setAt(e.target.value)} />
        </label>
      )}
      {type === 0 && (
        <label className="field wide">Show only (optional)
          <input inputMode="numeric" value={show} placeholder="All shares" onChange={(e) => setShow(e.target.value)} />
          <span className="help">Hides the rest of a big order. Traders call this an iceberg.</span>
        </label>
      )}
      {wrong && <p className="error wide" role="alert">{wrong}</p>}
      <button className={`send wide ${side === 0 ? 'buy' : 'sell'}`} type="submit" disabled={sim.down || sim.full}>
        {side === 0 ? 'Buy' : 'Sell'} {parseShares(qty) ? count(parseShares(qty)!) : ''} {type !== 4 && parsePrice(at) ? `at ${price(parsePrice(at)!)}` : ''}
      </button>
    </form>
  )
}
