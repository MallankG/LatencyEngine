import type { SimState } from './engine/types'

export interface Mission {
  id: string
  panel: string // where to go for it
  title: string
  text: string
  done: (s: SimState, loss: readonly [number, number]) => boolean
}

export const missions: Mission[] = [
  {
    id: 'trade', panel: 'order', title: 'Buy some shares',
    text: 'Send a market order. It takes the best sell orders in the book.',
    done: (s) => s.user.notes.some((n) => n.type === 3),
  },
  {
    id: 'wait', panel: 'book', title: 'Wait in line',
    text: 'Click a buy price in the book and send a limit order. Then drag its amber line in the chart.',
    done: (s) => s.user.orders.length > 0,
  },
  {
    id: 'cable', panel: 'wire', title: 'Unplug one cable',
    text: 'Click cable A. The trader misses nothing, because cable B carries the same messages.',
    done: (s, loss) => loss.includes(100) && loss.some((l) => l < 100) && s.feed.lostA + s.feed.lostB > 20 && !s.gap && !s.silent,
  },
  {
    id: 'repair', panel: 'packets', title: 'Lose the same message twice',
    text: 'Let both cables lose packets. The trader finds the holes and asks for what is missing.',
    done: (s) => s.feed.resent > 0,
  },
  {
    id: 'crash', panel: 'crash', title: 'Crash it, bring it back',
    text: 'The exchange does every order from its journal again. The two fingerprints must match.',
    done: (s) => !s.down && s.recovery.commands > 0 && s.recovery.before === s.recovery.after,
  },
  {
    id: 'auction', panel: 'auction', title: 'Run an auction',
    text: 'Let orders pile up, then trade them all at one price.',
    done: (s) => !s.auction && s.auctionShares > 0,
  },
]
