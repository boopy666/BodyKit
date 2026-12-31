# Changelog

## 1.0.0

- Calories come from each character's own fitness record in the game, found on any layer (was a fixed address that only
  Vodka had). Every bite past the 125 cap counts by its food, for whoever eats, so either character can feed the other.
  Counting finished meals stays as the fallback.
- Weights and fullness per save slot (`saves.ini`). Loading a save is no longer mistaken for sleep.
- Every copy of a character gets the body: the companion, the wardrobe's preview, the pause menu's model. The companion
  slims after its own lean days too.
- Arms Clear Hips: hanging arms are held out as the hips grow.
- The pause menu's weight hook goes in front of VISE's instead of switching off.
- Heavy Weight and Vice Physique are named in a notice when loaded (they shape the same controls).
- Keyframes (up to 4 per character), the Hourglass gain order, Pace (Slow, Normal, Fast, Custom), Hold Weight.
- First-run setup: who gains, body type, pace.
- Weight History (menu and `history.csv`) and Profiles (export and import a body as one file).
- Random Body removed. Diagnostics only with `dev=1` in `livegain.ini`. Ate a Meal, Burn It Off and the Weight slider
  moved to Live Gain > Testing.
- Settings from 0.x are set to the Normal pace once (bites past the cap count now: the old rates would be far too fast).

## 0.3.0

- The pause menu's WEIGHT line follows Live Gain, from the game's own number to Full Weight (350 lb Lucia, 400 lb Jason).

## 0.2.3

- No image size check: runs under Vodka Continued's Native renderer and Larp More Better's converted game.
- Hold With Keys (Ctrl, Shift or Alt with BodyKit's keys); `bodykit.ini` written on first start; Pause and Scroll Lock.

## 0.2.2

- Who Gains (both, Lucia only, Jason only) and built-in full-weight templates for both characters.

## 0.2.0 and 0.2.1

- Any Food: everything eaten counts with no setup; Not Food: Last Item takes a wrong meal back.
- Fullness in proportion to the belly's size (Fullness When Slim).

## 0.1.x

- The stats overlay (F1 cycles overlay, menu, hidden), the grouped menu, Gain Order, Fullness, calorie re-arming after a
  character switch, snapping the day's calories to the game's steps, clothes fit in 0.1 cm steps.
- First standalone release: Body Shape from Kerosene, Live Gain, the calorie trigger, meals from eating, daily loss,
  saved shapes.
