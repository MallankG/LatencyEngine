import { useState, type CSSProperties } from 'react'
import { Pause, Play, SkipForward } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { Toggle } from '@/components/ui/toggle'
import { cn } from '@/lib/utils'
import type { Engine } from '../engine/useEngine'
import { clock, count, dayOfFile, dollars, middle, price, profit, shares } from '../format'
import { Book } from '../parts/Book'
import { Chart } from '../parts/Chart'
import { Moving } from '../parts/Moving'
import { measure, Panel } from '../parts/Panel'
import { OpenDay } from '../parts/OpenDay'
import type { Source } from '../engine/types'
import { Trades } from '../parts/Trades'

const OPEN = 9.5 * 3600

export function Replay({ engine }: { engine: Engine }) {
  const { replay: r, send } = engine
  const [chosen, setChosen] = useState<Source | null>(null)
  // Show the wanted time until the worker says that this jump is done. Else an
  // older state can move the slider back between the browser's "input" and
  // "change" events, and the second event would undo the jump.
  const [wanted, setWanted] = useState({ no: 0, time: 0 })
  if (!r) return <p className="py-20 text-center text-muted-foreground">Preparing the day…</p>

  const m = r.maker
  const source: Source = chosen ?? (r.file ? 'nasdaq' : 'demo')
  const choose = (what: Source) => {
    setChosen(what)
    send({ kind: 'source', what })
  }
  const switcher = (
    <div className="flex w-fit divide-x divide-input overflow-hidden rounded-md border border-input" role="group" aria-label="Data">
      {([['demo', 'Demo data'], ['nasdaq', 'Past Nasdaq day']] as const).map(([what, name]) => (
        <Toggle key={what} pressed={source === what} onClick={() => choose(what)} className="rounded-none px-4">{name}</Toggle>
      ))}
    </div>
  )
  if (source === 'nasdaq' && !r.file)
    return (
      <>
        <div className="cover"><div className={cn(measure, 'flex flex-wrap items-center gap-x-8 gap-y-3 py-4')}>
          {switcher}
          <p role="note" className="min-w-0 flex-1 basis-80"><strong className="font-semibold">Real market data of a past day, not live.</strong> <span className="text-muted-foreground">You download the day from Nasdaq, and this page plays it.</span></p>
        </div></div>
        <div className={cn(measure, 'pt-3 sm:pt-4')}><Panel title="Open a Nasdaq day" className="max-w-3xl"><OpenDay engine={engine} /></Panel></div>
      </>
    )
  const date = dayOfFile(r.file)
  const at = r.jump < wanted.no ? wanted.time : r.time
  const hasOpening = r.start < OPEN && r.end > OPEN
  return (
    <>
      <div className="cover"><div className={cn(measure, 'grid gap-3 py-3')}>
        <div className="flex flex-wrap items-center gap-x-8 gap-y-2">
          {switcher}
          <p role="note" className="min-w-0 flex-1 basis-80 text-[15px]">
            <strong className="font-semibold">{r.file ? (date ? `Nasdaq, ${date}. Past data, not live.` : 'Past data, not live.') : 'Made-up data, not real prices.'}</strong>{' '}
            <span className="text-muted-foreground">{r.file ? `Your file ${r.file} stays on your computer: this page does not send it anywhere.` : 'Twelve invented companies, written in the same file format Nasdaq uses.'}</span>
          </p>
        </div>
        <div className="flex flex-wrap items-center gap-x-6 gap-y-3 border-t pt-3">
          <div className="grid grid-cols-4 gap-1.5 max-sm:w-full sm:flex sm:flex-wrap" role="group" aria-label="Stock">
            {r.stocks.map((s) => (
              <Toggle key={s.locate} variant="outline" pressed={s.locate === r.locate} onClick={() => send({ kind: 'stock', locate: s.locate })} className="px-2 font-semibold sm:px-3">{s.name}</Toggle>
            ))}
          </div>
          <Moving key={r.locate} value={r.last} text={r.last ? price(r.last) : 'No price yet'} className="big text-[2rem] leading-none font-bold" />
          <span className="text-[15px] text-muted-foreground">{r.trading ? 'Trading' : 'Not trading: only collecting orders'}</span>
        </div>
      </div></div>

      <div className={cn(measure, 'pt-3 sm:pt-4')}>
      <div className="field mb-px flex flex-wrap items-center gap-x-5 gap-y-3 bg-card px-3 py-2.5 sm:px-4">
        <Button className="w-24" onClick={() => send({ kind: 'play', playing: !r.playing })}>{r.playing ? <Pause /> : <Play />}{r.playing ? 'Pause' : 'Play'}</Button>
        <div className="flex divide-x divide-input overflow-hidden rounded-md border border-input" role="group" aria-label="Speed">
          {[1, 10, 100].map((v) => (
            <Toggle key={v} size="sm" pressed={r.speed === v} onClick={() => send({ kind: 'speed', speed: v })} className="num rounded-none px-3">{v}x</Toggle>
          ))}
        </div>
        <label className="time min-w-60 flex-1">
          <span className="num text-sm text-muted-foreground [&_b]:text-base [&_b]:text-foreground"><b>{clock(r.time)}</b> of {clock(r.start, false)} to {clock(r.end, false)}</span>
          <input type="range" aria-label="Time of day" aria-valuetext={clock(r.time)} min={r.start} max={r.end} step={1} value={at}
            style={{ '--at': `${(100 * (at - r.start)) / Math.max(r.end - r.start, 1)}%` } as CSSProperties}
            onChange={(e) => {
              const next = { no: Math.max(wanted.no, r.jump) + 1, time: Number(e.target.value) }
              setWanted(next)
              send({ kind: 'seek', ...next })
            }} />
        </label>
        {hasOpening && <Button variant="outline" onClick={() => { send({ kind: 'seek', time: OPEN - 5 }); send({ kind: 'play', playing: true }) }}><SkipForward />To the opening auction</Button>}
      </div>

      <div className="grid gap-px md:grid-cols-[280px_minmax(0,1fr)] xl:grid-cols-[280px_minmax(0,1fr)_340px]">
        <Panel title="Order book"><Book bids={r.bids} asks={r.asks} maker={m} /></Panel>
        <div className="grid min-w-0 grid-rows-[auto_1fr] gap-px">
          <Panel title="Price"><Chart candles={r.candles} seconds={10} bids={r.bids} asks={r.asks} /></Panel>
          <Panel title="Trades"><Trades prints={r.prints} /></Panel>
        </div>
        <div className={cn('side grid min-w-0 gap-px md:col-span-2 md:grid-cols-2 xl:col-span-1 xl:grid-cols-1', r.file ? 'xl:grid-rows-[auto_auto_1fr]' : 'xl:grid-rows-[auto_1fr]')}>
          <Panel title="What the engine did">
            <dl className="facts">
              <div><dt>Messages read</dt><dd>{count(r.done)} of {count(r.messages)}</dd></div>
              <div><dt>Last auction</dt><dd>{r.auctionShares ? `${count(r.auctionShares)} at ${price(r.auctionPrice)}` : 'none yet'}</dd></div>
              <div><dt>Shares traded</dt><dd>{count(r.volume)}</dd></div>
            </dl>
            <p className="mt-2 text-xs text-muted-foreground">The file holds no finished book, only single messages such as "order added" and "order traded". The C++ code builds the book from them.</p>
          </Panel>
          <Panel title="Market maker (estimate)">
            <dl className="facts">
              <div><dt>Would buy at / sell at</dt><dd>{m.bid ? price(m.bid) : 'none'} / {m.ask ? price(m.ask) : 'none'}</dd></div>
              <div><dt>Shares it would own</dt><dd>{shares(m.position ?? 0)}</dd></div>
              <div><dt>Trades</dt><dd>{count(m.fills ?? 0)}</dd></div>
              <div><dt>Profit</dt><dd>{dollars(profit(m.cash ?? 0, m.position ?? 0, middle(r)), true)}</dd></div>
            </dl>
            <p className="mt-2 text-xs text-muted-foreground">Only an estimate. The past cannot react to our orders, so a trade counts only when the market went past our price. Fees are left out.</p>
          </Panel>
          {r.file && <Panel title="Open another day"><OpenDay engine={engine} /></Panel>}
        </div>
      </div>
      </div>
    </>
  )
}
