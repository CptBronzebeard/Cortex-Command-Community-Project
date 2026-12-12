Lockstep online multiplayer for Cortex Command, built on the Cortex Command Community Project.

Every player's machine runs the whole game, and only the players' input goes over the network, so it plays like a local game rather than a video stream.

## How to play

1. Everyone downloads **the same release**, unzips it, and runs `Cortex Command.exe`.
2. The host: main menu → **Multiplayer** → **Host** → pick the activity, scene and number of players → **Host game**. The lobby then shows the addresses the others can join at.
3. The others: main menu → **Multiplayer** → **Join** → the host's address → **Join game**.
4. The game starts once everyone has joined.

Everyone has to play the same release on the same OS, at the same game resolution (Settings → Video). The host's UDP port 27450 has to be reachable: on a LAN it is as is; over the internet, forward it on the router, or use a virtual LAN such as Tailscale or ZeroTier.

- **Pausing** (Esc) lets the others play on, and the paused game catches up when unpaused. The host pausing pauses everyone.
- **A game that desyncs** restarts itself and catches up on its own.
- **A game that crashes** can rejoin: start it again and join the same host.

Command line: `-activity <Type> "<Activity>" "<Scene>" -lockstep-host <port> -lockstep-players <count>` to host, `-lockstep-join-auto <address[:port]>` to join.

---

## Как играть

1. Все скачивают **один и тот же релиз**, распаковывают и запускают `Cortex Command.exe`.
2. Хост: главное меню → **Multiplayer** → **Host** → миссия, карта, число игроков → **Host game**. В лобби будут адреса для подключения.
3. Остальные: главное меню → **Multiplayer** → **Join** → адрес хоста → **Join game**.
4. Игра начнётся, когда подключатся все.

У всех должны быть одинаковые релиз, ОС и игровое разрешение (Settings → Video). У хоста должен быть доступен UDP-порт 27450: в локальной сети он доступен и так, через интернет его нужно пробросить на роутере или воспользоваться виртуальной сетью вроде Tailscale или ZeroTier.

- **Пауза** (Esc): остальные играют дальше, после паузы игра догоняет. Пауза у хоста останавливает всех.
- **Рассинхрон:** игра сама перезапускается и догоняет.
- **Вылет:** запустите игру снова и подключитесь к тому же хосту, она вернёт вас на место.
