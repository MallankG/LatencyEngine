import { useId, useState } from 'react'
import { FileUp } from 'lucide-react'
import { buttonVariants } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { NativeSelect, NativeSelectOption } from '@/components/ui/native-select'
import { Progress } from '@/components/ui/progress'
import { cn } from '@/lib/utils'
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
        <Progress aria-label="How much of the file is read" value={Math.round(100 * opening.share)} className="my-2" />
        <p className="text-sm text-muted-foreground">It stops at 9:45, so it does not need the whole file.</p>
      </>
    )
  return (
    <>
      <ol className="grid list-decimal gap-5 pl-5 marker:font-semibold [&_[data-slot=native-select-wrapper]]:w-full">
        <li>
          <div className="grid gap-1.5 text-sm">
            <label htmlFor={`${id}d`}>Choose a day. Nasdaq offers no newer ones for free</label>
            <NativeSelect id={`${id}d`} value={day.file} onChange={(e) => setDay(days.find((d) => d.file === e.target.value) ?? days[0])}>
              {days.map((d) => <NativeSelectOption key={d.file} value={d.file}>{d.name}</NativeSelectOption>)}
            </NativeSelect>
          </div>
          <p className="mt-3 text-sm">Paste this into a terminal. It downloads the part until 9:45:</p>
          <code className="my-2 block rounded-md border bg-muted px-3 py-2 text-xs [overflow-wrap:anywhere] select-all">curl -r 0-{day.part} -o {day.file} {FOLDER}{day.file}</code>
          <p className="text-sm text-muted-foreground [&_a]:underline">No terminal? Take a whole day from <a href={FOLDER} rel="noreferrer">Nasdaq's folder</a>: 3 to 18 GB.</p>
        </li>
        <li>
          <div className="grid gap-1.5 text-sm">
            <label htmlFor={id}>Choose up to 5 stocks</label>
            <Input id={id} type="text" inputMode="text" autoCapitalize="characters" spellCheck={false} value={text} aria-invalid={!stocks} onChange={(e) => setText(e.target.value)} />
          </div>
          {!stocks && <p className="mt-1 text-sm font-semibold text-destructive">Write 1 to 5 tickers, for example AAPL, MSFT.</p>}
        </li>
        <li>
          <label className={cn(buttonVariants(), 'cursor-pointer has-disabled:opacity-50 has-focus-visible:outline-2 has-focus-visible:outline-offset-2 has-focus-visible:outline-ring')}><FileUp />Open the file
            <input type="file" className="sr-only" disabled={!stocks} onChange={(e) => {
              const f = e.target.files?.[0]
              if (f && stocks) send({ kind: 'open', file: f, stocks })
              e.target.value = ''
            }} />
          </label>
          <p className="mt-2 text-sm text-muted-foreground">The page reads it on your computer and plays the day until 9:45. Nothing is uploaded.</p>
        </li>
      </ol>
      {fileError && <p className="mt-3 text-sm font-semibold text-destructive" role="alert">{fileError}</p>}
    </>
  )
}
