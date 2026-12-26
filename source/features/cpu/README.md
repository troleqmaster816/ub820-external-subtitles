# Optional CPU wait optimization

The shipped `sub/modules.cfg` shows the control in UB820 Helper with the
optimization Off:

```ini
[cpu]
enabled=1
optimize=off
```

With Off, nothing is loaded into the kernel. Choose **CPU optimization → On**
in Helper to turn it on. `enabled=0` hides the control (also the default when
`modules.cfg` has no `[cpu]` section). The choice is saved after the
player confirms the change. A saved choice in `sub/ub820_menu.cfg` takes precedence
over the initial value in `modules.cfg`, as with the other Helper settings.
If saving fails, the menu reports that the change was applied but not saved.

The kernel component is loaded into RAM only when optimization is first
requested. Off restores the original instructions; the inactive component
remains resident until the kernel restarts. The helper does not unload it or
repeat an uncertain activation automatically. An unavailable result is not
reported as a successful On or Off.

Before automatically applying a saved On, Helper writes a nonzero marker
called `auto_on_armed` in the `[cpu]` section of `sub/ub820_menu.cfg`.
Helper asks to clear it after verifying a manual Off or checking that
optimization is still on after 30 minutes. A failed clear stays pending.
If the marker is still set at the next start (for example
after a freeze, or a power cycle within those 30 minutes), the
optimization is not turned on automatically; the menu says so and **On** can
still be chosen by hand. If the marker cannot be saved, the automatic On is
skipped. An unreadable menu configuration at startup also leaves automatic On
disabled for that run. You can still select On in the menu.

If the kernel component reports an unexpected state while its identity is
verified, choosing **Off** still restores the original instructions. Other
states need a player restart.

This is experimental. Firmware 1.82 has passed short tests of menus, remote and
front-panel controls, Blu-ray playback, external subtitles, pause, seeking and
chapter changes. Firmware 1.85 has matching build guards but has not been tested
with this CPU optimization on a player. Extended playback and power/standby/CEC
behavior remain to be verified.

The immutable kernel artifact, its source, license and reproducible build inputs
are documented in [kernel/README.md](kernel/README.md). Kernel operations run in
a separate worker so that the Helper event loop can continue responding.
