import { useState } from 'react'
import type { Engine } from '../engine/useEngine'

const steps = [
  { panel: 'book', title: 'The order book', text: 'Everyone who wants to buy or sell waits in this list, sorted by price. At the same price, whoever came first trades first. Click a price to use it in your own order.' },
  { panel: 'order', title: 'Your order', text: 'Buy 200 shares with a market order and see which waiting orders it takes. Then try a limit order below the price: it waits, and you see your name in the book.' },
  { panel: 'packets', title: 'Lost packets', text: 'Networks lose data. Set both cables to 40% and the trader keeps finding holes in the message numbers. It asks only for what is missing, and its book stays right.' },
  { panel: 'crash', title: 'A crash', text: 'Crash the exchange and start it again. It does every order from its journal once more, in the same order, and ends in exactly the same state. The two fingerprints prove it.' },
  { panel: 'auction', title: 'An auction', text: 'Collect orders for some seconds, then finish. One price is chosen so that the most shares change hands.' },
]
const speeds = [
  { what: 'One order, 100,000 orders waiting in 100 stocks', ours: 42, plain: 256 },
  { what: 'A slow cancel (only 1 in 100 takes longer)', ours: 236, plain: 967 },
]

export function HowItWorks({ engine, onTry }: { engine: Engine; onTry: (panel: string) => void }) {
  const { golden: g, send } = engine
  const [asked, setAsked] = useState(false)
  const equal = g && g.engine === g.wantEngine && g.day === g.wantDay && g.cash === g.wantCash
  return (
    <div className="how">
      <section>
        <h2>A short tour</h2>
        <ol className="tour">
          {steps.map((s) => (
            <li key={s.panel}>
              <h3>{s.title}</h3>
              <p>{s.text}</p>
              <button onClick={() => onTry(s.panel)}>Try it: {s.title.toLowerCase()}</button>
            </li>
          ))}
        </ol>
      </section>

      <section>
        <h2>What is real here</h2>
        <p>The exchange, its messages, the repair of lost ones, the order book, the market maker and its risk limits are the same C++ code that runs on Linux, compiled to WebAssembly so a browser can run it.</p>
        <p>Simulated are the network, the clock, the traders and the journal, which lives in memory instead of a file. Nothing you do here leaves your computer.</p>
        <p>You can check that both versions agree. Your browser runs a fixed market with lost packets, an auction and a crash, and compares the result with the one from Linux.</p>
        <button onClick={() => { setAsked(true); send({ kind: 'golden' }) }}>Run the check</button>
        <div role="status">
          {asked && !g && <p>Running…</p>}
          {g && (
            <dl className="facts">
              <div><dt>Linux</dt><dd className="hash">{g.wantEngine}</dd></div>
              <div><dt>Your browser</dt><dd className="hash">{g.engine}</dd></div>
              <div><dt>Result</dt><dd>{equal ? 'Exactly the same' : 'Different! Please report this.'}</dd></div>
            </dl>
          )}
        </div>
      </section>

      <section>
        <h2>How fast it is</h2>
        <p><b>Measured on Linux, not in this browser.</b> Times are in nanoseconds: billionths of a second. The simple version keeps its orders in the sorted list that comes with C++ (<code>std::map</code>).</p>
        {speeds.map((s) => (
          <figure key={s.what} className="bars">
            <figcaption>{s.what}</figcaption>
            <div><span>This engine</span><span className="track"><i className="ours" style={{ width: `${(100 * s.ours) / 967}%` }} /><b>{s.ours} ns</b></span></div>
            <div><span>Simple version</span><span className="track"><i style={{ width: `${(100 * s.plain) / 967}%` }} /><b>{s.plain} ns</b></span></div>
          </figure>
        ))}
        <dl className="facts">
          <div><dt>Nasdaq messages read per second</dt><dd>8.0 million</dd></div>
          <div><dt>One full Nasdaq day, 268.7 million messages</dt><dd>30 to 35 seconds</dd></div>
          <div><dt>From market news to the trader's answer, over the network code</dt><dd>7.3 µs (half are faster)</dd></div>
        </dl>
        <p className="help">µs: microseconds, millionths of a second.</p>
      </section>

      <section>
        <h2>The code</h2>
        <p>Every design choice is written down with what it costs, and there is a course that explains the project from the start.</p>
        <p><a href="https://github.com/MallankG/LatencyEngine">LatencyEngine on GitHub</a></p>
      </section>
    </div>
  )
}
