Lockstep online multiplayer for Cortex Command, built on the Cortex Command Community Project.

Every player's machine runs the whole game, and only the players' input goes over the network, so it plays like a local game rather than a video stream.

## How to play

1. Everyone downloads **the same release**, unzips it, and runs `Cortex Command.exe`.
2. The host: main menu → **Multiplayer** → **Host** → pick the activity, scene and number of players → **Host game**. The lobby then shows the game code and the addresses the others can join by.
3. The others: main menu → **Multiplayer** → **Join** → the game code or the host's address → **Join game**.
4. The game starts once everyone has joined.

Everyone has to play the same release on the same OS, at any resolution.

**Interface scale**: Settings → Video → **Interface Scale** (1x to 4x) makes the menus, the HUD and text bigger at high resolutions, without zooming the game in. In a multiplayer game, the menus are laid out for 960x540 on every machine, so the interface is scaled to fit that automatically (2x at 1920x1080).

**Over the internet**, either:
- set the same **Rendezvous server** in the Multiplayer window, and join by the **game code** the host gets. The server gets the players through their routers' NATs, with no port forwarding. Someone has to run the server, `LockstepRendezvous-linux-x86_64` from this release, on a machine with a public IP address and UDP port 61111 open, such as a small VPS. See [Tools/LockstepRendezvous](https://github.com/CptBronzebeard/Cortex-Command-Community-Project/tree/lockstep-mp/Tools/LockstepRendezvous). It can't get through if both routers are symmetric NATs, as some mobile networks are;
- or join by the host's address, with the host's UDP port 27450 forwarded on its router, or over a virtual LAN such as Tailscale or ZeroTier.

On a LAN, joining by the host's address just works.

- **Controls delay**: the host's controls respond right away. Everyone else's are delayed by about their ping to the host plus a couple of frames (a 100 ms ping gives about 150 ms), as their input has to get to the host and back. The host should be whoever has the best connection to the others. To make up for the delay, the view turns and a few dots show where your actor will aim right away, and menu cursors move right away; the actor itself, moving and shooting, follows once the input gets through.
- **Pausing** (Esc) lets the others play on, and the paused game catches up when unpaused. The host pausing pauses everyone.
- **A game that desyncs** restarts itself and catches up on its own.
- **A game that crashes** can rejoin: start it again and join the same host.
- **The host's settings**: whoever joins from the menu plays with the host's gameplay settings that change how the game plays out (like the physics time step and item limits), mods and global scripts, for that game only. Joining from the command line with different ones is refused, saying what differs.
- **If games stop matching**, the console says which part of the game went differently (random numbers, actors, items, particles, terrain...). If it keeps happening, send the logs from both machines (`LogConsole.txt`, `AbortLog.txt`).

Command line: `-activity <Type> "<Activity>" "<Scene>" -lockstep-host <port> -lockstep-players <count> [-lockstep-rendezvous <server>]` to host, `-lockstep-join-auto <address[:port] or code> [-lockstep-rendezvous <server>]` to join.

---

## Как играть

1. Все скачивают **один и тот же релиз**, распаковывают и запускают `Cortex Command.exe`.
2. Хост: главное меню → **Multiplayer** → **Host** → миссия, карта, число игроков → **Host game**. В лобби будут код игры и адреса для подключения.
3. Остальные: главное меню → **Multiplayer** → **Join** → код игры или адрес хоста → **Join game**.
4. Игра начнётся, когда подключатся все.

У всех должны быть одинаковый релиз и ОС, разрешение может быть любым.

**Масштаб интерфейса**: Settings → Video → **Interface Scale** (от 1x до 4x) увеличивает меню, HUD и текст на высоких разрешениях, не приближая саму игру. В сетевой игре меню у всех раскладываются под 960x540, поэтому масштаб интерфейса подбирается под это автоматически (2x при 1920x1080).

**Через интернет** есть два способа:
- указать у всех один и тот же **Rendezvous server** в окне Multiplayer и подключаться по **коду игры**, который получит хост. Сервер проводит игроков через NAT их роутеров, проброс портов не нужен. Кто-то должен запустить сервер (`LockstepRendezvous-linux-x86_64` из этого релиза) на машине с публичным IP и открытым UDP-портом 61111, например на дешёвом VPS. Подробности в [Tools/LockstepRendezvous](https://github.com/CptBronzebeard/Cortex-Command-Community-Project/tree/lockstep-mp/Tools/LockstepRendezvous). Не сработает, если у обоих симметричный NAT (бывает у мобильных операторов);
- подключаться по адресу хоста. Для этого у хоста на роутере пробрасывается UDP-порт 27450, либо все сидят в виртуальной сети вроде Tailscale или ZeroTier.

В локальной сети просто подключайтесь по адресу хоста.

- **Задержка управления**: у хоста управление срабатывает сразу. У остальных оно запаздывает примерно на их пинг до хоста плюс пару кадров (при пинге 100 мс выходит около 150 мс), потому что их ввод должен дойти до хоста и вернуться. Хостом лучше быть тому, у кого лучшая связь с остальными. Чтобы задержка меньше чувствовалась, камера и несколько точек сразу показывают, куда будет целиться ваш боец, а курсоры в меню двигаются без задержки; сам боец (движение, стрельба) догоняет, когда ввод дойдёт.
- **Пауза** (Esc): остальные играют дальше, после паузы игра догоняет. Пауза у хоста останавливает всех.
- **Рассинхрон:** игра сама перезапускается и догоняет.
- **Вылет:** запустите игру снова и подключитесь к тому же хосту, она вернёт вас на место.
- **Настройки хоста:** кто подключается через меню, играет с настройками хоста, влияющими на ход игры (шаг физики, лимит предметов и т. п.), его модами и глобальными скриптами, только на эту игру. Подключение из командной строки с другими настройками отклоняется с перечнем отличий.
- **Если игры разошлись**, консоль пишет, в чём именно (случайные числа, бойцы, предметы, частицы, ландшафт...). Если повторяется, пришлите логи с обеих машин (`LogConsole.txt`, `AbortLog.txt`).
