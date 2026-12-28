import { useEffect, useRef, useState } from 'react'
import { ArrowLeft, ArrowRight } from 'lucide-react'
import { Button } from '@/components/ui/button'

const steps = [
  { at: '', title: 'A stock exchange in your browser', text: 'The traders are made up, but the exchange is real C++ code. You can trade on it, and you can break it. Want a quick look around?' },
  { at: 'wire', title: 'See the messages travel', text: 'The exchange tells the trader about every change, over two cables. Click a cable to unplug it, or switch the exchange off.' },
  { at: 'book', title: 'The order book', text: 'Everyone who is waiting to buy or sell. Click a price to put it into your own order, then send it.' },
  { at: 'price', title: 'The price chart', text: 'Your waiting orders show up as amber lines. Drag one to change its price. "Depth" shows how many shares wait at each price.' },
  { at: 'break', title: 'Break it', text: 'Lose packets, crash the exchange or run an auction, and watch how it repairs itself.' },
  { at: 'pages', title: 'Two more pages', text: '"Nasdaq replay" plays a whole trading day, also a real one that you download. "How it works" explains the parts.' },
  { at: 'missions', title: 'Start here', text: 'Six small things to try. "Show me" takes you to the right place, and each one gets a tick when it is done.' },
]
const GAP = 14

// Puts the card next to the spot: on whichever side it fits. On a phone it
// stays at the bottom.
function place(spot: DOMRect | null, w: number, h: number) {
  const vw = document.documentElement.clientWidth
  const vh = innerHeight
  const middle = { left: (vw - w) / 2, top: (vh - h) / 2 }
  if (!spot) return middle
  const bottom = { left: middle.left, top: vh - h - 12 }
  if (vw < 640) return bottom
  const top = Math.min(Math.max(spot.top, 12), vh - h - 12)
  const left = Math.min(Math.max(spot.left, 12), vw - w - 12)
  if (spot.right + GAP + w <= vw - 12) return { left: spot.right + GAP, top }
  if (spot.left - GAP - w >= 12) return { left: spot.left - GAP - w, top }
  if (spot.bottom + GAP + h <= vh - 12) return { left, top: spot.bottom + GAP }
  if (spot.top - GAP - h >= 12) return { left, top: spot.top - GAP - h }
  return bottom
}

export function Tour({ onEnd }: { onEnd: () => void }) {
  const [no, setNo] = useState(0)
  const dialog = useRef<HTMLDialogElement>(null)
  const hole = useRef<HTMLDivElement>(null)
  const card = useRef<HTMLDivElement>(null)
  const next = useRef<HTMLButtonElement>(null)
  const step = steps[no]
  const last = no === steps.length - 1

  useEffect(() => {
    const from = scrollY
    if (!dialog.current!.open) dialog.current!.showModal()
    next.current!.focus()
    return () => scrollTo(0, from)
  }, [])

  // The page behind keeps moving, so look where the spot is on every frame.
  useEffect(() => {
    const target = step.at ? document.getElementById(step.at) : null
    target?.scrollIntoView({ block: innerWidth < 640 ? 'start' : 'center' })
    let frame = 0
    const follow = () => {
      frame = requestAnimationFrame(follow)
      const r = target?.getBoundingClientRect() ?? null
      const h = hole.current!.style
      h.left = `${r ? r.left - 6 : innerWidth / 2}px`
      h.top = `${r ? r.top - 6 : innerHeight / 2}px`
      h.width = `${r ? r.width + 12 : 0}px`
      h.height = `${r ? r.height + 12 : 0}px`
      const c = card.current!
      const p = place(r, c.offsetWidth, c.offsetHeight)
      c.style.left = `${p.left}px`
      c.style.top = `${p.top}px`
    }
    follow()
    return () => cancelAnimationFrame(frame)
  }, [step])

  return (
    <dialog ref={dialog} onClose={onEnd} aria-label="Walkthrough" className="tour">
      <div ref={hole} className="tour-hole" />
      <div ref={card} className="tour-card">
        <div aria-live="polite">
          {no > 0 && <p className="num mb-1 text-xs text-muted-foreground">{no} of {steps.length - 1}</p>}
          <h2 className="text-lg font-semibold">{step.title}</h2>
          <p className="mt-1 text-sm text-muted-foreground">{step.text}</p>
        </div>
        <div className="mt-4 flex items-center gap-2">
          {!last && <Button variant="ghost" className="-ml-3" onClick={onEnd}>Skip</Button>}
          <div className="ml-auto flex gap-2">
            {no > 0 && <Button variant="outline" size="icon" aria-label="Back" onClick={() => setNo(no - 1)}><ArrowLeft /></Button>}
            <Button ref={next} onClick={() => (last ? onEnd() : setNo(no + 1))}>
              {no === 0 ? 'Show me around' : last ? 'Start' : 'Next'}{!last && <ArrowRight />}
            </Button>
          </div>
        </div>
      </div>
    </dialog>
  )
}
