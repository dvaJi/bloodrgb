# Contributing

Fixes, new devices and hardware reports are welcome. You do not need to own the hardware to
help, but you do need to say so.

## Before you open a pull request

- `blood check`, `blood test` and a build must pass (see [docs/development.md](./docs/development.md)). CI runs all three.
- A fix comes with a test that fails without it.
- Titles follow [Conventional Commits](https://www.conventionalcommits.org), like `fix(hid): ...`.
- One change per pull request.
- Say where a protocol comes from: your own capture, a datasheet or a project whose licence allows it.
- Only add files you wrote or whose licence allows it. Plugins, effects and scripts from SignalRGB or another
  program do not belong here, not even as test data: write a small one of your own (`testdata/`).
- Your changes are published under the [MIT License](./LICENSE).

## Tested or untested

A pull request that touches code talking to hardware says one of these in its description, and
a check looks for it:

- `Hardware: untested`. It can be merged. The device is listed as "not tested yet".
- `Hardware: tested`, with proof.

### Proof

1. Commit, build, and run this with the device connected and other RGB programs closed:

   ```
   bloodrgb prove --plugin "Your Device" --dir <plugins> --code <commit>
   ```

   `<commit>` is `git rev-parse --short=7 HEAD`. For lights without a plugin, play the effect
   `proof:<commit>` with `netleds run` or `fusion2-run`.
2. It plays eight colours worked out from that commit, twice, after a dark pause. Film the device
   the whole time, without cuts.
3. Add `Device`, `Code` and `Video` to the description.

Another commit gives other colours, so an old or borrowed video does not match. The check says
which colours the video must show and refuses hardware code that changed after the tested commit.
A person still watches the video: this makes faking a test harder, not impossible.

## Safety rules

These hold for every change. `hardware_tests.blood` checks the first three.

- Never write to memory data, memory write-protect or power controller addresses, or to a
  monitor's identity. Do not loosen `bus_write_blocked` to make a plugin work.
- Never write to a device that was not recognised.
- A device is listed as tested only with a report whose video was checked (`hardware_reports`).
- No firmware updates, and no saving to a device's permanent memory while an effect plays.
- No fan or voltage control.

## For maintainers

- Read the "For the reviewer" summary of the **Pull request** check first.
- Changes to `hardware.blood`, its tests, `vendor/bus_win.c`, `vendor/nvbus_win.c` or `.github/`
  change the rules themselves. Read them line by line.
- `bloodrgb proof-code <commit>` prints the colours a video must show.
- Plugin (`.dll`, `.js`) and executable files in a pull request are not run before reading them.
