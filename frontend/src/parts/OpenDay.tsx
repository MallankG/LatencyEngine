import { useId, useState } from 'react'
import type { Engine } from '../engine/useEngine'
import { clock, parseStocks } from '../format'

const FOLDER = 'https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/'
// Nasdaq offers no newer days for free. `part`: bytes that reach past 9:45.
const days = [
  { file: 'S121825-v50.txt.gz', name: '18 December 2025 (newest, 1.3 GB)', part: 1_300_000_000 },
  { file: '12302019.NASDAQ_ITCH50.gz', name: '30 December 2019 (small, 0.3 GB)', part: 320_000_000 },
]

export function OpenDay({ engine }: { engine: Engine }) {
  const { opening, fileError, send } = engine
  const [text, setText] = useState('AAPL, MSFT')
  const [day, setDay] = useState(days[0])
  const id = useId()
  const stocks = parseStocks(text)
  if (opening)
    return (
      <>
        <p role="status">Reading the file… {opening.time ? `at ${clock(opening.time)}` : ''}</p>
        <progress aria-label="How much of the file is read" value={opening.share} />
        <p className="help">It stops at 9:45, so it does not need the whole file.</p>
      </>
    )
  return (
    <>
      <ol className="steps">
        <li>
          <div className="field">
            <label htmlFor={`${id}d`}>Choose a day. Nasdaq offers no newer ones for free</label>
            <select id={`${id}d`} value={day.file} onChange={(e) => setDay(days.find((d) => d.file === e.target.value) ?? days[0])}>
              {days.map((d) => <option key={d.file} value={d.file}>{d.name}</option>)}
            </select>
          </div>
          <p className="next">Paste this into a terminal. It downloads the part until 9:45:</p>
          <code className="command">curl -r 0-{day.part} -o {day.file} {FOLDER}{day.file}</code>
          <p className="help">No terminal? Take a whole day from <a href={FOLDER} rel="noreferrer">Nasdaq's folder</a>: 3 to 18 GB.</p>
        </li>
        <li>
          <div className="field">
            <label htmlFor={id}>Choose up to 5 stocks</label>
            <input id={id} type="text" inputMode="text" autoCapitalize="characters" spellCheck={false} value={text} aria-invalid={!stocks} onChange={(e) => setText(e.target.value)} />
          </div>
          {!stocks && <p className="error">Write 1 to 5 tickers, for example AAPL, MSFT.</p>}
        </li>
        <li>
          <label className="file">Open the file
            <input type="file" disabled={!stocks} onChange={(e) => {
              const f = e.target.files?.[0]
              if (f && stocks) send({ kind: 'open', file: f, stocks })
              e.target.value = ''
            }} />
          </label>
          <p className="help">The page reads it on your computer and plays the day until 9:45. Nothing is uploaded.</p>
        </li>
      </ol>
      {fileError && <p className="error" role="alert">{fileError}</p>}
    </>
  )
}
