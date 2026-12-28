# 031: The look of the page

## Problem

The first page worked, but it was plain: tables, and text about things nobody could see. The most interesting part, messages that get lost and repaired, was only a row of counters.

## Options

| Option | Good | Bad |
|---|---|---|
| Keep our own CSS | No new packages | Every control is ours to build, also for keyboard and screen readers |
| A finished component package | Fast to start | Looks like every other page that uses it, hard to change |
| **shadcn/ui with Tailwind** | Good controls whose source is copied into our repository, so we can change it | More files, and updates must be copied by hand |

## Choice

shadcn/ui in `frontend/src/components/ui`, with our own colours: blue buys, red sells, amber is always the visitor. The price chart, the depth view and the live map are our own drawings.

The **live map** draws pulses from the engine's own counters: how many packets were sent, lost and sent again since the last update. It is slowed down and draws only a few pulses when there are many, and it says so. A real message needs about a millisecond here, which nobody could follow.

The page is drawn like a **chip maker's data book**, as the sister volume of QuantBench: one cover colour on top, ink on plain paper below, and thin lines instead of cards. The cables of the live map are lines of a timing diagram, and each message is a pulse. The rules are in [frontend/DESIGN.md](../../../frontend/DESIGN.md).

A first visit starts with a **walkthrough** of six stops, with a Skip button. It is the browser's own `<dialog>`, so the keyboard, Esc and screen readers work without a package.

## Why

A visitor understands "two cables, so losing one is fine" after one click on a cable. Reading it takes longer and is forgotten faster.

## What it costs us

- The script grew to about 120 KB (packed), mostly the controls.
- Our security header forbids styles that a script adds to the page. Some shadcn/ui parts do that (dialogs, the fancy select, the usual toasts). We do not use those: the select is the browser's own, and the toasts are ours. We kept the strict header.
- The map is not exact: a pulse stands for a message, but not for one particular message.

## When it would be the wrong choice

For a page with one form and a table. Plain CSS is enough there.

## How to check it

The browser tests send the same security header as the real site and fail on any message in the browser's error log. They unplug cables on the map, drag an order in the chart and finish several of the things to try, as a computer and as a phone.

shadcn/ui: MIT License, Copyright (c) 2023 shadcn.
