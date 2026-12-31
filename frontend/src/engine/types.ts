// The shapes that engine/wasm/bindings.cpp writes. Prices count 1/10,000 dollar.
export type Level = [price: number, shares: number, orders: number]
export type Print = [no: number, time: number, price: number, shares: number, side: number]
export type Candle = [time: number, open: number, high: number, low: number, close: number, shares: number]

export interface Market {
  time: number // seconds since midnight
  trading: boolean
  bids: Level[]
  asks: Level[]
  prints: Print[]
  candles: Candle[]
  volume: number
  first: number
  last: number
  auctionPrice: number
  auctionShares: number // 0: no auction yet
}
export interface Quotes {
  position: number
  cash: number
  fills: number
  bid: number
  bidQty: number
  ask: number
  askQty: number
}
export interface UserOrder { id: string; side: 0 | 1; price: number; left: number; shown: number }
export interface Note {
  no: number
  time: number
  type: number
  reason: number
  side: 0 | 1
  price: number
  qty: number
  leaves: number
  auction: boolean
}
export interface SimState extends Market {
  down: boolean
  auction: boolean
  full: boolean
  published: number
  received: number
  gap: boolean
  silent: boolean
  same: boolean
  journal: number
  feed: {
    sentA: number; lostA: number; sentB: number; lostB: number
    duplicates: number; gaps: number; requests: number; resent: number; repairMs: number
  }
  maker: Quotes & { on: boolean; orders: number }
  user: { position: number; cash: number; orders: UserOrder[]; notes: Note[] }
  recovery: { commands: number; before: string; after: string }
}
export interface ReplayState extends Market {
  start: number
  end: number
  messages: number
  done: number
  stocks: { name: string; locate: number }[]
  maker: Partial<Quotes>
  playing: boolean
  speed: number
  locate: number // the stock shown
  jump: number // `no` of the last seek that is done
  file: string // empty: the demo day
}
// Three exchanges that keep the same journal.
export interface Machine {
  up: boolean
  leading: boolean
  ready: boolean // leads, and has everything that was agreed before
  term: number // number of the last election it knows
  journal: number
  agreed: number
  applied: number
  resting: number
  same: (1 | 0 | -1)[] // books compared with each machine: equal, different, nothing to compare
}
export type Moving = [from: number, to: number, way: number, kind: number] // kind: 0 orders, 1 answers and heartbeats, 2 votes
export type MyRequest = [no: number, side: 0 | 1, price: number, qty: number, filled: number, state: number, answers: number]
export type ClusterNews = [no: number, time: number, what: number, machine: number, term: number]
export interface ClusterState {
  time: number
  leader: number // -1: nobody
  silent: number // seconds since the last market data
  messages: number
  asked: number
  again: number
  machines: Machine[]
  moving: Moving[]
  orders: MyRequest[]
  news: ClusterNews[]
  market: Omit<Market, 'time'>
}
export interface Golden {
  engine: string; day: string; cash: number
  wantEngine: string; wantDay: string; wantCash: number
}

export type SimCall =
  | ['sim_new', number]
  | ['sim_order', side: number, type: number, qty: number, price: number, display: number]
  | ['sim_cancel', string]
  | ['sim_replace', id: string, qty: number, price: number]
  | ['sim_auction', number]
  | ['sim_loss', number, number]
  | ['sim_cut', number]
  | ['sim_crash']
  | ['sim_restart']
  | ['sim_maker', number]
  | ['sim_rate', number]

export type ClusterCall =
  | ['clu_power', machine: number, on: number]
  | ['clu_order', side: number, qty: number, price: number]

export type Source = 'demo' | 'nasdaq'
export interface Opening { share: number; time: number } // share: how much of the file is read, 0 to 1

export type Request =
  | { kind: 'show'; what: 'sim' | 'replay' | 'cluster' | 'none' }
  | { kind: 'pause'; paused: boolean }
  | { kind: 'sim'; call: SimCall }
  | { kind: 'cluster'; call: ClusterCall }
  | { kind: 'open'; file: File; stocks: string }
  | { kind: 'source'; what: Source }
  | { kind: 'play'; playing: boolean }
  | { kind: 'speed'; speed: number }
  | { kind: 'seek'; time: number; no?: number }
  | { kind: 'stock'; locate: number }
  | { kind: 'golden' }

export type Reply =
  | { kind: 'sim'; state: SimState }
  | { kind: 'replay'; state: ReplayState }
  | { kind: 'cluster'; state: ClusterState }
  | { kind: 'golden'; result: Golden }
  | { kind: 'opening'; progress: Opening }
  | { kind: 'opened' }
  | { kind: 'file-error'; text: string }
  | { kind: 'broken'; text: string }
