# History, explanations and the interface kit

Three parts that work together and can be used one by one.

| Part | Files | What it does |
|---|---|---|
| History | `src/gamestate/history.*` | Writes down a few values of the player's country on every day of the game, keeps them in the save, and answers questions about them |
| Explanations | `src/gui/explain.*` | Cards that open beside a value, can be kept open, and lead on to the next one; the window with the charts |
| Kit | `src/gui/gui_kit.*` | Pages described from top to bottom. Measures, wraps, draws, scrolls, and listens to mouse and keyboard |

## Example: a new metric from start to finish

Prestige was added by these steps. Nothing else had to be touched.

**1. Read it.** In `history.cpp`:

```cpp
float prestige(sys::state& state, dcon::nation_id n, dcon::ideology_id) {
	return nations::prestige_score(state, n);
}
```

and in `list_metrics`:

```cpp
add("prestige", unit::whole, &prestige);
```

The key is stored in saves. Never rename it.

**2. Name it.** In `assets/localisation/en-US/kit.csv`:

```
alice_history_prestige;Prestige
alice_history_prestige_about;How highly the world thinks of us.
```

From now on it is recorded every day, saved, offered as a tab in the history window, and has a card.

**3. Attach its explanation to a line.** In the `build` of any surface:

```cpp
auto m = *history::find_metric(state, "prestige");
s.row("prestige", words(state, "alice_history_prestige"), kit::exact(m.kind, history::value_now(state, n, m)),
	{}, {}, kit::tone::gold, "metric:prestige"); // the last one is the subject
```

Resting the mouse on the line opens the card, a click keeps it. From an element that is not made with the kit:

```cpp
explain::open(state, *this, -1, "metric:prestige", true);
```

**4. Show its history.**

```cpp
s.buttons({ kit::button{ "history", "History", [](sys::state& q) { show_history(q, "prestige"); } } });
```

**5. Test it.** `-headless -history-test RUS 800 x x x` compares every recorded point of every metric with the value the game had on that day, before and after saving.

## Rules worth keeping

* **One judge.** `requirements_of` asks `trigger::evaluate` for every condition. A page never compares numbers itself. `-needs-test RUS ENG x x x` sets values just below, on and just above every limit of every project and compares rows with the rule.
* **No rounding onto a limit.** `kit::share(value, limit)` shows more digits until the two differ. `kit::exact_money` rounds down.
* **Subjects, not pointers.** A card keeps only the name of what it explains (`metric:treasury`, `need:foc_rus_end_serfdom:2`) and looks it up whenever it is drawn up. If it is gone, the card closes.
* **A change is not a cause.** The records say when a value moved. Marks say what else happened at that time. No text may claim that one led to the other.
* **Own country only.** `record_day` writes the books of the player's country. Nothing about others can be looked up.
* **Buttons check twice.** What a button does is judged again when it is pressed, and by the command when it is carried out.

## A page

```cpp
class my_page : public kit::window {
	std::string title_of(sys::state& state) override { return "My page"; }
	void build(sys::state& state, kit::sheet& s) override {
		s.section("Money");
		s.row("treasury", "Treasury", "£72,500", "£75,000 needed", "£2,500 short", kit::tone::bad, "metric:treasury");
		s.buttons({ kit::button{ "go", "Begin", [](sys::state& q) { /* ... */ }, false, "We are £2,500 short" } });
	}
	void build_foot(sys::state& state, kit::sheet& s) override { } // stays in sight below what scrolls
};
```

Say what there is, never where it goes. Give every row and button an id that stays the same: the focus of the keyboard hangs on it.

## Keys

| Key | |
|---|---|
| P, or a click on the card | keep the card open |
| Backspace, Escape | close the deepest card, then the history window, then the tree |
| Tab, Shift + Tab | next or previous line or button |
| Enter | press it. The space bar still stops and starts the time |
| Up, Down | scroll |
| Left, Right | on a chart: walk from point to point |

## Settings of the player

`interface_kit.txt` in the settings folder: size of the text (1, 1.25, 1.5), how long the mouse has to rest before a card opens (`delay`, milliseconds, 0: only on a click), and the places of windows. Deleting the file, or "Reset layout", brings back the usual ones. It is never part of a save.

## What is kept, and how much

Every day for a year, and the last day of every month for the campaign. 6 bytes a point. Saves from before load as they did, and the history begins on that day. Older versions of the game skip the record. Multiplayer saves do not contain it.
