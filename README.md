# aeroswipe

Four-finger trackpad swipes that switch [AeroSpace](https://github.com/nikitabobko/AeroSpace) workspaces on macOS.

Reads raw touch frames from the private `MultitouchSupport` framework instead of an event tap, so it survives sleep/wake and needs no Accessibility permission. Inspired by [aerospace-swipe](https://github.com/acsandmann/aerospace-swipe).

## Install

```sh
make install                                   # ~/.local/bin/aeroswipe + launch agent
mkdir -p ~/.config/aeroswipe && cp config.example ~/.config/aeroswipe/config
make restart
```

Turn off System Settings → Trackpad → More Gestures → *Swipe between full-screen applications*, or macOS will compete for the gesture.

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
