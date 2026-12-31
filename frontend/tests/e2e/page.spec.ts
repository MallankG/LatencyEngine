import { expect, test, type Locator, type Page } from '@playwright/test'
import { packedDay } from '../day'

const panel = (page: Page, name: string) => page.getByRole('region', { name, exact: true })
const fact = (page: Page, box: string, name: string | RegExp) =>
  panel(page, box).locator('.facts > div').filter({ hasText: name }).locator('dd')

// Moves a slider with the keyboard: to its start, then in steps of 5.
async function lose(box: Locator, cable: string, percent: number) {
  const slider = box.getByRole('slider', { name: `Cable ${cable}` })
  await slider.press('Home')
  for (let i = 0; i < percent / 5; i++) await slider.press('ArrowRight')
  await expect(slider).toHaveAttribute('aria-valuenow', String(percent))
}

let problems: string[]
test.beforeEach(async ({ page }) => {
  problems = []
  if (!test.info().title.startsWith('walkthrough')) await page.addInitScript(() => localStorage.setItem('tour', 'seen'))
  page.on('pageerror', (e) => problems.push(String(e)))
  page.on('console', (m) => { if (m.type() === 'error' && !m.text().includes('vercel.live')) problems.push(m.text()) })
})
test.afterEach(async ({ page }) => {
  expect(problems).toEqual([])
  const extra = await page.evaluate(() => document.documentElement.scrollWidth - innerWidth)
  expect(extra, 'nothing sticks out sideways').toBeLessThanOrEqual(0)
})

test('buy, wait, change, cancel', async ({ page }) => {
  await page.goto('/')
  const order = panel(page, 'Your order')
  const account = panel(page, 'Your account')
  await order.getByLabel('Type').selectOption({ label: 'Market' })
  await order.getByLabel('Shares').fill('300')
  await order.getByRole('button', { name: /^Buy 300/ }).click()
  await expect(account.locator('.account dd').first()).toHaveText('300')
  await expect(account.getByRole('list', { name: /What happened/ })).toContainText('Bought')

  await order.getByLabel('Type').selectOption({ label: 'Limit' })
  await order.getByLabel('Shares', { exact: true }).fill('1000')
  await order.getByLabel('Price ($)').fill('50')
  await order.getByLabel(/Show only/).fill('100')
  await order.getByRole('button', { name: 'Buy 1,000 at 50.00' }).click()
  await expect(account).toContainText('Buy 1,000 at 50.00, showing 100')
  await account.getByRole('button', { name: 'Change' }).click()
  await account.getByLabel('Shares').fill('400')
  await account.getByRole('button', { name: 'Save' }).click()
  await expect(account).toContainText('Buy 400 at 50.00')
  await account.getByRole('button', { name: 'Cancel' }).click()
  await expect(account).toContainText('You have no waiting orders.')

  await order.getByLabel('Price ($)').fill('5.555')
  await order.getByRole('button', { name: /^Buy/ }).click()
  await expect(order.getByRole('alert')).toContainText('dollars and cents')
})

test('a price from the book goes into the order', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Pause' }).click()
  const pick = panel(page, 'Order book').locator('tbody').last().getByRole('button').first()
  const text = await pick.textContent()
  await pick.click()
  await expect(panel(page, 'Your order').getByLabel('Price ($)')).toHaveValue(text!)
  await panel(page, 'Your order').getByRole('button', { name: /^Buy 200/ }).click()
  await page.getByRole('button', { name: 'Go on' }).click()
  await expect(panel(page, 'Your account').getByRole('list', { name: /What happened/ })).toContainText('Buy order waits')
})

test('lost packets are repaired', async ({ page }) => {
  await page.goto('/')
  const box = panel(page, 'Lose packets')
  await lose(box, 'A', 35)
  await lose(box, 'B', 35)
  await expect.poll(async () => Number(await fact(page, 'Lose packets', 'Times it had to wait').textContent())).toBeGreaterThan(3)
  await lose(box, 'A', 0)
  await lose(box, 'B', 0)
  await expect(fact(page, 'Lose packets', 'Messages at the trader')).toHaveText('Complete')
  await box.getByRole('button', { name: /Cut both/ }).click()
  await expect(fact(page, 'Lose packets', 'Messages at the trader')).toHaveText(/Silent/)
  await expect(fact(page, 'Lose packets', 'Messages at the trader')).toHaveText('Complete')
  await expect(fact(page, 'Lose packets', "Trader's book")).toHaveText('Same as the exchange')
})

test('crash and recovery', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Crash it', exact: true }).click()
  await expect(fact(page, 'Crash the exchange', /^Exchange/)).toHaveText('Crashed')
  await expect(panel(page, 'Your order').getByRole('button', { name: /^Buy/ })).toBeDisabled()
  await page.getByRole('button', { name: 'Start it again' }).click()
  await expect(fact(page, 'Crash the exchange', 'Result')).toHaveText('Exactly the same exchange')
  await expect(fact(page, 'Crash the exchange', /^Exchange/)).toHaveText('Open')
})

test('auction', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Start collecting orders' }).click()
  await expect(panel(page, 'Order book')).toContainText('Prices overlap')
  await page.getByRole('button', { name: /Finish/ }).click()
  await expect(fact(page, 'Run an auction', 'Last auction')).toHaveText(/shares at/)
  await expect(page.getByRole('button', { name: 'Start collecting orders' })).toBeVisible()
})

test('replay: play, pause, jump, other stock', async ({ page }) => {
  await page.goto('/#nasdaq')
  await expect(page.getByText('Made-up data, not real prices.')).toBeVisible()
  await page.getByRole('button', { name: '1x', exact: true }).click()
  await page.getByRole('button', { name: 'To the opening auction' }).click()
  await expect(page.getByText('Not trading: only collecting orders')).toBeVisible()
  await expect(fact(page, 'What the engine did', 'Last auction')).toHaveText(/^[\d,]+ at 18\d\.\d\d$/, { timeout: 10_000 })
  await page.getByRole('button', { name: '100x' }).click()
  const time = page.getByLabel('Time of day')
  await expect.poll(async () => Number(await time.inputValue())).toBeGreaterThan(34_300)
  await page.getByRole('button', { name: 'Pause' }).click()
  await time.fill(String(9.75 * 3600))
  await expect(page.locator('.time b')).toHaveText('9:45:00')
  await page.getByRole('button', { name: 'BOLT' }).click()
  await expect(page.getByRole('button', { name: 'BOLT' })).toHaveAttribute('aria-pressed', 'true')
  await expect.poll(async () => Number(await page.locator('.big').textContent())).toBeLessThan(80)
})

test('past Nasdaq day: wrong files, a packed file, and back to the demo', async ({ page }) => {
  await page.goto('/#nasdaq')
  const demo = page.getByRole('button', { name: 'Demo data' })
  const real = page.getByRole('button', { name: 'Past Nasdaq day' })
  await expect(demo).toHaveAttribute('aria-pressed', 'true')
  await real.click()
  await expect(page.getByText('Real market data of a past day, not live.')).toBeVisible()

  const file = page.getByLabel('Open the file')
  const wrong = page.getByRole('alert')
  await file.setInputFiles({ name: 'photo.png', mimeType: 'image/png', buffer: Buffer.from('not a market') })
  await expect(wrong).toHaveText('Could not open photo.png: not an ITCH 5.0 file.')
  await file.setInputFiles({ name: 'bad.gz', mimeType: 'application/gzip', buffer: Buffer.from([0x1f, 0x8b, 1, 2, 3]) })
  await expect(wrong).toHaveText('Could not open bad.gz: it is damaged.')

  const day = { name: 'S121825-v50.txt.gz', mimeType: 'application/gzip', buffer: packedDay() }
  await page.getByLabel('Choose up to 5 stocks').fill('nope')
  await file.setInputFiles(day)
  await expect(wrong).toHaveText('Could not open S121825-v50.txt.gz: none of these stocks is in it: NOPE.')
  await page.getByLabel('Choose up to 5 stocks').fill('one,two,three,four,five,six')
  await expect(file).toBeDisabled()
  await page.getByLabel('Choose up to 5 stocks').fill('aapl, msft')
  await file.setInputFiles(day)

  await expect(page.getByText('Nasdaq, 18 December 2025. Past data, not live.')).toBeVisible()
  await expect(page.getByRole('group', { name: 'Stock' }).getByRole('button')).toHaveText(['AAPL', 'MSFT'])
  await page.getByLabel('Time of day').fill(String(9.5 * 3600 + 1))
  await page.getByRole('button', { name: 'MSFT' }).click()
  await expect(panel(page, 'Order book')).toContainText('200.01')

  await demo.click()
  await expect(page.getByText('Made-up data, not real prices.')).toBeVisible()
  await real.click() // still there, without opening the file again
  await expect(page.getByRole('button', { name: 'MSFT' })).toBeVisible()
})

test('chart can be read as a table and with the keyboard', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Pause' }).click()
  await page.getByRole('img', { name: /Price chart/ }).press('ArrowLeft')
  await expect(page.locator('.tip')).toContainText('shares')
  await page.getByRole('button', { name: 'Show as table' }).click()
  await expect(panel(page, 'Price').getByRole('table')).toBeVisible()
})

test('tour and the check against Linux', async ({ page }) => {
  await page.goto('/#how')
  await page.getByRole('button', { name: 'Run the check' }).click()
  await expect(page.getByText('Exactly the same')).toBeVisible()
  await page.getByRole('button', { name: 'Try it: a crash' }).click()
  await expect(panel(page, 'Crash the exchange')).toBeInViewport()
  await expect(panel(page, 'Crash the exchange')).toBeFocused()
})

test('unplug one cable, then both, on the map', async ({ page }) => {
  await page.goto('/')
  const wire = panel(page, 'Live wire')
  const a = wire.getByRole('button', { name: /Cable A|A$/ })
  await a.click()
  await expect(a).toHaveAttribute('aria-pressed', 'true')
  await expect(page.getByRole('button', { name: 'Unplug one cable, done' })).toBeVisible()
  await expect(wire).toContainText('Complete')
  const b = wire.getByRole('button', { name: /B$/ })
  await b.click()
  await expect(wire).toContainText('Silent')
  await a.click()
  await b.click()
  await expect(wire).toContainText('Complete')
  await expect(page.getByRole('button', { name: 'Lose the same message twice, done' })).toBeVisible()
  await wire.getByRole('button', { name: 'Power off the exchange' }).click()
  await expect(wire).toContainText('Crashed')
  await wire.getByRole('button', { name: 'Power on the exchange' }).click()
  await expect(page.getByRole('button', { name: 'Crash it, bring it back, done' })).toBeVisible()
  // Another tab and back: the cables and the missions are as they were.
  await a.click()
  await page.getByRole('link', { name: 'How it works' }).click()
  await page.getByRole('link', { name: 'Simulator' }).click()
  await expect(a).toHaveAttribute('aria-pressed', 'true')
  await expect(page.getByText('3 of 6 done')).toBeVisible()
})

test('drag a waiting order in the chart, and pick a price there', async ({ page }) => {
  await page.goto('/')
  await panel(page, 'The other traders').getByRole('slider').press('Home') // a calm market
  const order = panel(page, 'Your order')
  const best = Number(await panel(page, 'Order book').locator('tbody').last().getByRole('button').nth(4).textContent())
  await order.getByLabel('Price ($)').fill(best.toFixed(2))
  await order.getByRole('button', { name: /^Buy 200/ }).click()
  const chart = page.getByRole('img', { name: /Price chart/ })
  const line = chart.locator('[data-order] rect')
  await expect(line).toBeVisible()
  await chart.evaluate((e) => e.scrollIntoView({ block: 'center' })) // not under the bar at the top
  const from = (await line.boundingBox())!
  await page.mouse.move(from.x + 20, from.y + 12)
  await page.mouse.down()
  await page.mouse.move(from.x + 20, from.y + 40, { steps: 4 })
  await page.mouse.up()
  const account = panel(page, 'Your account')
  await expect(account.getByRole('list', { name: /What happened/ })).toContainText('Order changed')
  await expect(account.locator('li').first()).not.toContainText(`at ${best.toFixed(2)}`)

  await order.getByLabel('Price ($)').fill('1')
  await chart.click({ position: { x: 200, y: 20 } })
  await expect(order.getByLabel('Price ($)')).not.toHaveValue('1')
})

test('depth, zoom, colours and the race', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Zoom in' }).click()
  await page.getByRole('tab', { name: 'Depth' }).click()
  await page.getByRole('img', { name: /^Depth/ }).hover({ position: { x: 20, y: 100 } })
  await expect(panel(page, 'Price')).toContainText('wanted down to')
  await page.getByRole('button', { name: 'Light colours' }).click()
  await page.reload()
  await expect(page.locator('html')).not.toHaveClass(/dark/)
  await page.getByRole('link', { name: 'How it works' }).click()
  await page.getByRole('button', { name: 'Race them' }).click()
  await expect(page.getByRole('button', { name: 'Racing…' })).toBeDisabled()
  await expect(page.getByRole('button', { name: 'Race them' })).toBeEnabled()
})

test('walkthrough: all stops, then never again unless asked', async ({ page }) => {
  await page.goto('/')
  const tour = page.getByRole('dialog', { name: 'Walkthrough' })
  await tour.getByRole('button', { name: 'Show me around' }).click()
  for (const name of ['wire', 'book', 'price', 'break', 'pages', 'missions']) {
    const card = tour.locator('.tour-card')
    await expect(async () => {
      const spot = (await page.locator(`#${name}`).boundingBox())!
      const hole = (await tour.locator('.tour-hole').boundingBox())!
      expect(Math.abs(hole.x + 6 - spot.x) + Math.abs(hole.y + 6 - spot.y)).toBeLessThan(3)
      const c = (await card.boundingBox())!
      const view = page.viewportSize()!
      expect(c.x >= 0 && c.y >= 0 && c.x + c.width <= view.width && c.y + c.height <= view.height).toBe(true)
      expect(spot.y, 'the spot is on the screen').toBeLessThan(view.height - 100)
    }).toPass()
    await tour.getByRole('button', { name: name === 'missions' ? 'Start' : 'Next' }).click()
  }
  await expect(tour).toBeHidden()
  await page.reload()
  await expect(panel(page, 'Order book')).toBeVisible()
  await expect(tour).toBeHidden()
  await page.getByRole('link', { name: 'How it works' }).click()
  await page.getByRole('button', { name: 'Walkthrough' }).click()
  await expect(tour).toBeVisible()
  await page.keyboard.press('Escape')
  await expect(tour).toBeHidden()
})

test('walkthrough: skip', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Skip' }).click()
  await expect(page.getByRole('dialog')).toBeHidden()
  await panel(page, 'Your order').getByRole('button', { name: /^Buy 200/ }).click()
  await page.reload()
  await expect(panel(page, 'Order book')).toBeVisible()
  await expect(page.getByRole('dialog')).toBeHidden()
})

test('the page stays where it is while trades come in', async ({ page }) => {
  await page.goto('/')
  await expect(panel(page, 'Trades')).toBeVisible()
  await page.evaluate(() => document.getElementById('break')!.scrollIntoView())
  const before = await page.evaluate(() => scrollY)
  await page.waitForTimeout(1500) // about 15 trades
  expect(await page.evaluate(() => scrollY)).toBe(before)
})

test('switch off the leader, and the market goes on', async ({ page }) => {
  test.setTimeout(90_000)
  await page.goto('/#cluster')
  const status = page.getByRole('status', { name: 'State of the cluster' })
  await expect(status).toContainText('the other two have the same journal')
  // Next to the order book, the list of trades uses the whole height.
  const list = (await page.getByLabel('Latest trades').last().boundingBox())!
  const box = (await panel(page, 'Latest trades').first().boundingBox())!
  expect(box.y + box.height - (list.y + list.height)).toBeLessThan(24)
  expect(list.height).toBeGreaterThan(300)
  const leader = Number((await status.textContent())!.match(/Exchange (\d) leads/)![1])
  await panel(page, 'Your orders').getByRole('button', { name: /^Buy 100/ }).click()
  await page.getByRole('button', { name: `Switch off Exchange ${leader}` }).click()
  await expect(status).toContainText('Nobody leads')
  await expect(status).toContainText('Trading goes on with two of three', { timeout: 20_000 })
  await expect(panel(page, 'Your orders').getByRole('row', { name: /^1 Buy 100/ })).toContainText(/In the book|traded|Traded/, { timeout: 10_000 })
  await expect(fact(page, 'Your orders', 'Orders that counted twice')).toHaveText('None')
  await page.getByRole('button', { name: `Switch on Exchange ${leader}` }).click()
  await expect(status).toContainText('the other two have the same journal')
  await expect(fact(page, `Exchange ${leader}`, 'Book compared')).toHaveText('Equal', { timeout: 15_000 })

  const now = Number((await status.textContent())!.match(/Exchange (\d) leads/)![1])
  for (const n of [1, 2, 3].filter((x) => x !== now)) await page.getByRole('button', { name: `Switch off Exchange ${n}` }).click()
  await expect(status).toContainText('Trading has stopped')
  await expect.poll(async () => parseFloat((await fact(page, 'What happened', 'Silent for').textContent())!), { timeout: 15_000 }).toBeGreaterThan(5)
})
