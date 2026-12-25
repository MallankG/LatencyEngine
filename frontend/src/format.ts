import type { Note } from './engine/types'

const whole = new Intl.NumberFormat('en-US', { maximumFractionDigits: 0 })
const money2 = new Intl.NumberFormat('en-US', { minimumFractionDigits: 2, maximumFractionDigits: 2 })

export const count = (n: number) => whole.format(n)
export const price = (p: number) => money2.format(p / 10_000)
export function dollars(p: number, sign = false) {
  const cents = Math.round(p / 100)
  const text = `$${money2.format(Math.abs(cents) / 100)}`
  return cents < 0 ? `−${text}` : sign && cents > 0 ? `+${text}` : text
}
export const shares = (n: number) => (n < 0 ? `−${count(-n)}` : count(n))
export function clock(seconds: number, withSeconds = true) {
  const s = Math.max(0, Math.floor(seconds))
  const two = (v: number) => String(v).padStart(2, '0')
  const text = `${Math.floor(s / 3600)}:${two(Math.floor(s / 60) % 60)}`
  return withSeconds ? `${text}:${two(s % 60)}` : text
}

// Nasdaq writes the day into the file name: S121825-v50.txt.gz, 12302019.NASDAQ_ITCH50.gz
export function dayOfFile(name: string): string {
  const m = /^S?(\d\d)(\d\d)(20\d\d|\d\d)(?!\d)/.exec(name)
  if (!m) return ''
  const year = m[3].length === 2 ? 2000 + Number(m[3]) : Number(m[3])
  const d = new Date(Date.UTC(year, Number(m[1]) - 1, Number(m[2])))
  if (d.getUTCMonth() !== Number(m[1]) - 1) return ''
  return d.toLocaleDateString('en-GB', { day: 'numeric', month: 'long', year: 'numeric', timeZone: 'UTC' })
}
// "aapl, msft" to "AAPL,MSFT". null: not a list of 1 to 5 tickers.
export function parseStocks(text: string): string | null {
  const names = [...new Set(text.toUpperCase().split(/[\s,]+/).filter(Boolean))]
  return names.length >= 1 && names.length <= 5 && names.every((n) => /^[A-Z.]{1,8}$/.test(n)) ? names.join(',') : null
}

// Typed text to a price of the engine. null: not a price in whole cents.
export function parsePrice(text: string): number | null {
  if (!/^\d{1,6}(\.\d{1,2})?$/.test(text.trim())) return null
  const p = Math.round(Number(text) * 100) * 100
  return p > 0 && p <= 2_000_000_000 ? p : null
}
export function parseShares(text: string): number | null {
  if (!/^\d{1,7}$/.test(text.trim())) return null
  const n = Number(text)
  return n > 0 && n <= 1_000_000 ? n : null
}

// Profit if everything were sold (or bought back) at the middle price now.
export const profit = (cash: number, position: number, mid: number) => cash + position * mid
export function middle(m: { bids: number[][]; asks: number[][]; last: number }) {
  const bid = m.bids[0]?.[0]
  const ask = m.asks[0]?.[0]
  return bid && ask && bid < ask ? (bid + ask) / 2 : m.last || bid || ask || 0
}

const reasons: Record<number, string> = {
  0: 'the connection to the exchange was lost',
  2: 'the number of shares is not allowed',
  3: 'the price is not allowed',
  4: 'this order type is not allowed here',
  5: 'that order is already gone',
  6: 'it would have traded at once, and this type may only wait',
  7: 'not enough shares were there to fill all of it',
  9: 'the exchange has no room for more orders',
  12: 'the "show only" amount is not allowed',
  13: 'only limit orders are accepted during an auction',
  14: 'the exchange does not allow it right now',
}
// One report from the exchange in plain words. Empty: not worth telling.
export function describe(n: Note): string {
  const side = n.side === 0 ? 'Buy' : 'Sell'
  const at = `${count(n.qty)} at ${price(n.price)}`
  switch (n.type) {
    case 2: return `Refused: ${reasons[n.reason] ?? 'the exchange refused it'}.`
    case 3: return `${n.side === 0 ? 'Bought' : 'Sold'} ${at}${n.auction ? ' in the auction' : ''}.`
    case 4: return n.leaves > n.qty
      ? `${side} order waits: ${count(n.leaves)} at ${price(n.price)}, showing ${count(n.qty)}.`
      : `${side} order waits: ${at}.`
    case 5:
      if (n.reason === 8) return `The rest (${count(n.qty)}) was cancelled: it would have traded with your own order.`
      if (n.reason === 10) return `Cancelled ${count(n.qty)}.`
      return `The rest (${count(n.qty)}) was cancelled.`
    case 6: return `Order made smaller: ${count(n.leaves)} left. It keeps its place.`
    case 7: return 'Order changed. It goes to the back of the queue.'
    case 8: return `Next ${count(n.qty)} shares of your iceberg are showing.`
    default: return ''
  }
}
