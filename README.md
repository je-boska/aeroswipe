# aeroswipe

Four-finger trackpad swipes that switch [AeroSpace](https://github.com/nikitabobko/AeroSpace) workspaces on macOS.

Reads raw touch frames from the private `MultitouchSupport` framework instead of an event tap for gesture detection, so recognition survives sleep/wake. Inspired by [aerospace-swipe](https://github.com/acsandmann/aerospace-swipe).

## Install

```sh
make install                                   # ~/.local/bin/aeroswipe + launch agent
mkdir -p ~/.config/aeroswipe && cp config.example ~/.config/aeroswipe/config
make restart
```

Turn off System Settings → Trackpad → More Gestures → *Swipe between full-screen applications*, or macOS will compete for the gesture.

With that gesture off, macOS turns a 4-finger swipe into ordinary horizontal scrolling. To stop that, aeroswipe also runs a scroll-wheel event tap that drops scroll events (and their trailing momentum) from the moment the swipe's fingers land until they all lift. This needs **Accessibility** permission (System Settings → Privacy & Security → Accessibility → add `~/.local/bin/aeroswipe`); the daemon picks the grant up within 5 s, no restart needed. Set `block_scroll = false` to turn it off. If a self-signed `local-codesign` certificate is in the login keychain the binary is signed with it, so the grant survives rebuilds.

## Config

`~/.config/aeroswipe/config` (`key = value`, then `make restart`):

| key           | default         | meaning                                        |
|---------------|-----------------|------------------------------------------------|
| `fingers`     | `4`             | finger count                                   |
| `distance`    | `0.10`          | travel to fire, fraction of trackpad width     |
| `ratio`       | `1.5`           | horizontal travel must be ≥ ratio × vertical   |
| `debug`       | `false`         | log per-frame movement                         |
| `swipe_left`  | next workspace  | shell command when fingers move left           |
| `swipe_right` | prev workspace  | shell command when fingers move right          |

One action per swipe; lift fingers to re-arm.

## Other

`make logs` tails `~/Library/Logs/aeroswipe.log`. `make uninstall` removes it.

## License

MIT
