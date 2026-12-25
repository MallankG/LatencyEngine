import { useState } from 'react'
import type { Engine } from '../engine/useEngine'
import { clock, count, dollars, middle, price, profit, shares } from '../format'
import { Book } from '../parts/Book'
import { Chart } from '../parts/Chart'
import { Panel } from '../parts/Panel'
import { Trades } from '../parts/Trades'

const MAX_FILE = 300 * 1024 * 1024
const OPEN = 9.5 * 3600

export function Replay({ engine }: { engine: Engine }) {
  const { replay: r, send, fileError } = engine
  const [tooBig, setTooBig] = useState('')
  // Show the wanted time until the worker says that this jump is done. Else an
  // older state can move the slider back between the browser's "input" and
  // "change" events, and the second event would undo the jump.
  const [wanted, setWanted] = useState({ no: 0, time: 0 })
  if (!r) return <p className="empty loading">Preparing the day…</p>

  const m = r.maker
  const open = async (f: File | undefined) => {
    if (!f) return
    if (f.size > MAX_FILE) return setTooBig('This file is over 300 MB. Cut out fewer stocks.')
    setTooBig('')
    send({ kind: 'open', name: f.name, data: await f.arrayBuffer() })
  }
  const hasOpening = r.start < OPEN && r.end > OPEN
  return (
    <>
      <p className="banner">
        {r.file
          ? <><b>Replay of your file {r.file}, not live.</b> It stays on your computer: this page does not send it anywhere.</>
          : <><b>Made-up data, not real prices.</b> Three invented companies, written in the same file format Nasdaq uses.</>}
      </p>

      <div className="strip">
        <div className="buttons" role="group" aria-label="Stock">
          {r.stocks.map((s) => (
            <button key={s.locate} aria-pressed={s.locate === r.locate} onClick={() => send({ kind: 'stock', locate: s.locate })}>{s.name}</button>
          ))}
        </div>
        <p className="stock"><span className="big">{r.last ? price(r.last) : 'No price yet'}</span></p>
        <p className="made">{r.trading ? 'Trading' : 'Not trading: only collecting orders'}</p>
      </div>

      <div className="player">
        <button className="strong" onClick={() => send({ kind: 'play', playing: !r.playing })}>{r.playing ? 'Pause' : 'Play'}</button>
        <div className="buttons" role="group" aria-label="Speed">
          {[1, 10, 100].map((v) => (
            <button key={v} aria-pressed={r.speed === v} onClick={() => send({ kind: 'speed', speed: v })}>{v}x</button>
          ))}
        </div>
        <label className="time">
          <span><b>{clock(r.time)}</b> of {clock(r.start, false)} to {clock(r.end, false)}</span>
          <input type="range" aria-label="Time of day" aria-valuetext={clock(r.time)} min={r.start} max={r.end} step={1} value={r.jump < wanted.no ? wanted.time : r.time}
            onChange={(e) => {
              const next = { no: Math.max(wanted.no, r.jump) + 1, time: Number(e.target.value) }
              setWanted(next)
              send({ kind: 'seek', ...next })
            }} />
        </label>
        {hasOpening && <button onClick={() => { send({ kind: 'seek', time: OPEN - 5 }); send({ kind: 'play', playing: true }) }}>To the opening auction</button>}
      </div>

      <div className="desk">
        <Panel title="Order book"><Book bids={r.bids} asks={r.asks} maker={m} /></Panel>
        <div className="middle">
          <Panel title="Price"><Chart candles={r.candles} seconds={10} /></Panel>
          <Panel title="Trades"><Trades prints={r.prints} /></Panel>
        </div>
        <div className="side">
          <Panel title="What the engine did">
            <dl className="facts">
              <div><dt>Messages read</dt><dd>{count(r.done)} of {count(r.messages)}</dd></div>
              <div><dt>Last auction</dt><dd>{r.auctionShares ? `${count(r.auctionShares)} at ${price(r.auctionPrice)}` : 'none yet'}</dd></div>
              <div><dt>Shares traded</dt><dd>{count(r.volume)}</dd></div>
            </dl>
            <p className="help">The file holds no finished book, only single messages such as "order added" and "order traded". The C++ code builds the book from them.</p>
          </Panel>
          <Panel title="Market maker (estimate)">
            <dl className="facts">
              <div><dt>Would buy at / sell at</dt><dd>{m.bid ? price(m.bid) : 'none'} / {m.ask ? price(m.ask) : 'none'}</dd></div>
              <div><dt>Shares it would own</dt><dd>{shares(m.position ?? 0)}</dd></div>
              <div><dt>Trades</dt><dd>{count(m.fills ?? 0)}</dd></div>
              <div><dt>Profit</dt><dd>{dollars(profit(m.cash ?? 0, m.position ?? 0, middle(r)), true)}</dd></div>
            </dl>
            <p className="help">Only an estimate. The past cannot react to our orders, so a trade counts only when the market went past our price. Fees are left out.</p>
          </Panel>
          <Panel title="Play a real day">
            <p>Nasdaq offers sample days for download. Cut a few stocks out with the tool <code>le_itch_cut</code> and open the result here.</p>
            <label className="file">Open a file
              <input type="file" onChange={(e) => { void open(e.target.files?.[0]); e.target.value = '' }} />
            </label>
            {r.file && <button onClick={() => send({ kind: 'made-up' })}>Back to the made-up day</button>}
            {(tooBig || fileError) && <p className="error" role="alert">{tooBig || fileError}</p>}
          </Panel>
        </div>
      </div>
    </>
  )
}
