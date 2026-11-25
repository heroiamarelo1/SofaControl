# Modo launcher — plano de implementação

Um ecrã inicial "de TV" dentro do SofaControl: grelha de blocos com capas, navegado com o comando, que deteta atalhos novos no ambiente de trabalho, sabe distinguir jogos de apps, muda sozinho para modo jogo e desinstala jogos sem teclado.

**É opcional.** Por defeito vem desligado; o SofaControl continua a funcionar exatamente como hoje para quem não o ativar.

---

## Estado (todas as fases implementadas)

| Fase | Estado | Notas / desvios ao plano original |
|---|---|---|
| 1. Esqueleto | ✅ | Abrir **e sair** com LB premido 1 s; B ficou reservado para "voltar" em menus/pastas. `--open-launcher` abre-o no arranque (teste sem comando). |
| 2. Atalhos reais | ✅ | `ShortcutWatcher` (thread própria). Nomes limpos ("- Atalho", ".exe"). Lança o próprio atalho via Explorador (sem elevação). |
| 3. Organização | ✅ | **Posições fixas na grelha** (col/linha por bloco) em vez de ordem; mover casa a casa com pré-visualização; largar dentro de pastas; secção "New" pode mudar de lugar. JSON próprio (`MiniJson`), sem dependências. |
| 4. Capas | ✅ | Steam CDN + SteamGridDB; 1×1 usa ícone do SteamGridDB a ocupar o bloco todo. Chave definida por botão na janela principal. |
| 5. Jogos | ✅ | `GameClassifier` (lojas, pastas de jogos, lista de jogos do Windows, Unity/Unreal, importações XInput/D3D12/Vulkan). Modo jogo automático + `GameSession` (processos). Apps: `AppWindowSession` (janelas novas) reabre o launcher ao fechar. A app/jogo lançado vem para a frente. |
| 6. Desinstalar | ✅ | Registo → Inno (`/VERYSILENT`), NSIS (`/S _?=`), MSI (`/qn`), Steam (`steam://uninstall`), senão Reciclagem com verificações de segurança. Espera a pasta estabilizar (Inno continua a apagar a partir de %TEMP%). |
| 7. Acabamentos | ✅ | Fundo "hero" do jogo selecionado com transição; corrigido o crash ao sair (`0xc0000409`, thread do índice de pesquisa por juntar). |

Ficheiros novos: `LauncherOverlay`, `LauncherLayout`, `ShortcutWatcher`, `ArtworkProvider`, `GameClassifier`, `GameSession`, `Uninstaller`, `RenamePrompt`, `ShellLaunch`, `MiniJson`. Dados: `%APPDATA%\SofaControl\launcher.json` e `artwork\`.

O resto deste documento é o plano original, mantido como referência.

---

## 1. Decisões fechadas

| Tema | Decisão |
|---|---|
| Ativação | Nova opção `LauncherEnabled` (defeito `0`) no `config.ini` + caixa de seleção na janela principal |
| Abrir o launcher | **LB premido 1 s** (só quando a opção está ativa; desligada, continua a ir para o ambiente de trabalho) |
| Atalhos novos | Entram logo na grelha, na secção **"Novos"** (sempre a mais à esquerda) |
| Organização | Secções (colunas) criadas pelo utilizador, pastas, 4 tamanhos de bloco |
| Capas | Steam: CDN oficial pelo AppID. Restantes: **SteamGridDB** (chave gratuita do utilizador) |
| Opções do bloco | Menu no **START**: Abrir · Mover · Tamanho · Mudar capa · Mover para… · Renomear · É jogo/É app · Desinstalar |
| Modo jogo | Ao abrir um **jogo**, muda sozinho para modo jogo; volta ao modo rato + launcher quando o jogo fecha |
| Desinstalar | Silencioso, com confirmação (A/B). Corre elevado (o SofaControl já arranca com "Highest") |

---

## 2. Onde liga ao código atual

O launcher é mais um ecrã sobreposto, igual em espírito ao `SearchOverlay` e ao `AltTabSwitcher`: enquanto está aberto, "come" o input do comando e o rato fica parado.

- **`AppConfig`** — novo campo `launcherEnabled_` (+ `SteamGridDbKey`, `GameFolders`), lido/gravado como os restantes.
- **`ControllerWindow`**
  - nova caixa de seleção "Launcher (ecrã inicial de TV)" no cartão de checkboxes;
  - membro `LauncherOverlay launcher_;`
  - no ciclo `OnTimer`, logo a seguir ao bloco do `altTabSwitcher_` (~`ControllerWindow.cpp:833`): se `launcher_.IsOpen()`, montar um `LauncherInput` e `return`.
- **`ControllerShortcuts::UpdateShouldersAndZoom`** — o LB premido 1 s chama um *callback* "home" em vez de `ShowDesktop()` quando o launcher está ativo.
- **`ModeManager`** — usado para a mudança automática para modo jogo (ver §7).

---

## 3. Ficheiros novos

| Ficheiro | Responsabilidade |
|---|---|
| `src/LauncherOverlay.{h,cpp}` | Janela em ecrã inteiro, desenho (Direct2D), navegação, menu START, modo "mover" |
| `src/LauncherLayout.{h,cpp}` | Modelo de dados (secções, pastas, blocos) + gravar/ler `launcher.json` |
| `src/ShortcutWatcher.{h,cpp}` | Vigia os dois ambientes de trabalho, lê `.lnk`/`.url`, avisa de novos/removidos |
| `src/ArtworkProvider.{h,cpp}` | Capas: Steam CDN, SteamGridDB, cache em disco, ícone como alternativa |
| `src/GameClassifier.{h,cpp}` | Pontuação jogo/app |
| `src/GameSession.{h,cpp}` | Vigia os processos do jogo lançado → volta ao modo rato |
| `src/Uninstaller.{h,cpp}` | Encontra e corre o desinstalador em modo silencioso |
| `third_party/nlohmann/json.hpp` | Leitura/escrita de JSON (cabeçalho único, licença MIT) |

Bibliotecas extra no `CMakeLists.txt`: `d2d1`, `dwrite`, `windowscodecs` (WIC), `winhttp`, `ole32`, `shlwapi`.

**Porquê Direct2D e não GDI+?** Muitas imagens grandes, escaladas com qualidade e com animação de seleção a 60 fps. O GDI+ consegue, mas fica pesado; o Direct2D usa a placa gráfica.

---

## 4. Dados guardados

`%APPDATA%\SofaControl\launcher.json`

```json
{
  "version": 1,
  "sections": [
    { "id": "new",   "name": "Novos", "fixed": true, "items": ["t1"] },
    { "id": "games", "name": "Jogos", "items": ["t2", "f1"] }
  ],
  "folders": { "f1": { "name": "Emuladores", "items": ["t3"] } },
  "tiles": {
    "t1": {
      "name": "Hollow Knight",
      "shortcut": "C:\\Users\\Public\\Desktop\\Hollow Knight.lnk",
      "target": "C:\\Games\\Hollow Knight\\hollow_knight.exe",
      "kind": "game", "kindLockedByUser": false,
      "size": "tall",
      "art": { "source": "steamgriddb", "gameId": 1234, "index": 0 }
    }
  },
  "ignored": ["C:\\Users\\Heroi\\Desktop\\Leia-me.lnk"]
}
```

Cache das imagens: `%APPDATA%\SofaControl\artwork\<id>_<tipo>.jpg`.

---

## 5. Atalhos

- Pastas vigiadas: `FOLDERID_Desktop` (resolve sozinho o caso do OneDrive) e `FOLDERID_PublicDesktop`.
- `ReadDirectoryChangesW` numa thread própria + **varredura completa ao arrancar** (apanha o que foi instalado com o SofaControl fechado).
- `.lnk` → `IShellLinkW` (destino, argumentos, ícone). `.url` → secção `[InternetShortcut]` (`URL`, `IconFile`).
- Ignorar automaticamente atalhos de desinstaladores, "Leia-me", sites genéricos.
- Atalho apagado → o bloco sai da grelha.
- **Pasta do jogo**: subir a partir do destino até ao filho direto de uma pasta de jogos (`C:\Games\Jogo\bin\x64\jogo.exe` → `C:\Games\Jogo`).

---

## 6. Capas

1. **Steam** (`steam://rungameid/<appid>`): `https://cdn.cloudflare.steamstatic.com/steam/apps/<appid>/library_600x900.jpg` (+ `header.jpg`, `library_hero.jpg`, `logo.png`). Sem chave.
2. **SteamGridDB** (com chave, `Authorization: Bearer <chave>`):
   - `GET /api/v2/search/autocomplete/<nome>` → id do jogo;
   - `GET /api/v2/grids/game/<id>?dimensions=600x900` (blocos altos), `…920x430` (largos), `/heroes/…` (fundo), `/logos/…`, `/icons/…`.
3. **Alternativa**: ícone grande do ficheiro (`IShellItemImageFactory`, 256 px) centrado sobre a cor dominante do ícone.

Formato escolhido segundo o tamanho do bloco: pequeno → ícone/logo, largo → 920×430, alto/grande → 600×900. "Mudar capa" percorre os resultados com LB/RB.

Pedidos HTTP com WinHTTP numa thread de fundo; a grelha aparece logo com ícones e as capas entram à medida que chegam.

---

## 7. Jogo ou app + modo jogo automático

**Pontuação** (≥ 3 → jogo):

| Pista | Pontos |
|---|---|
| Destino dentro de uma pasta de jogos (`C:\Games`, configurável) | +3 |
| Atalho de loja (`steam://`, `com.epicgames.launcher://`, `goggalaxy://`, …) | +3 |
| Listado pelo Windows em `HKCU\System\GameConfigStore\Children` | +3 |
| Pasta com `UnityPlayer.dll`, `Engine\Binaries`, `steam_api*.dll`, `*.pak` | +2 |
| `.exe` importa `d3d12`/`vulkan-1`/`xinput*` | +1 |
| Em `Program Files` com editora "de apps" (Microsoft, Adobe, Google…) | −2 |

Escolha manual no menu → `kindLockedByUser = true`, nunca mais é recalculada.

**Modo jogo automático:**
1. Ao abrir um bloco "jogo": mudar para modo jogo **antes** de lançar (o jogo tem de ver o comando quando arranca).
2. `GameSession` verifica a cada ~2 s se ainda há algum processo cujo `.exe` esteja dentro da pasta do jogo (`EnumProcesses` + `QueryFullProcessImageNameW`). Isto apanha os jogos que abrem um launcher e depois o jogo.
3. Quando já não há nenhum (com 5 s de tolerância): voltar ao modo rato e reabrir o launcher.
4. Jogos de loja sem pasta conhecida (Steam): ler `InstallDir` do `appmanifest_<id>.acf` da biblioteca do Steam.

**Lançar sem elevação:** o SofaControl corre como administrador e tudo o que lança herdaria isso. Os jogos/apps são lançados através do Explorador (`IShellDispatch2::ShellExecute` obtido da janela do ambiente de trabalho), que corre como utilizador normal.

---

## 8. Desinstalar

Ordem de tentativas:
1. Registo `…\Uninstall` (HKLM, HKLM\WOW6432Node, HKCU): entrada cujo `InstallLocation` coincide com a pasta do jogo. Usar `QuietUninstallString` se existir.
2. Detetar o tipo e acrescentar o modo silencioso:
   - Inno Setup (`unins000.exe`): `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART`
   - NSIS: `/S _?=<pasta>` (o `_?=` faz o processo esperar a sério)
   - MSI: `msiexec /x {GUID} /qn /norestart`
3. Steam: `steam://uninstall/<appid>` (mostra a confirmação do próprio Steam).
4. Sem desinstalador: enviar a pasta para a **Reciclagem** (`IFileOperation` com `FOFX_RECYCLEONDELETE`), com segunda confirmação.

Depois: confirmar que a pasta desapareceu/ficou vazia, remover o atalho e o bloco. Ecrã de progresso no launcher enquanto corre.

---

## 9. Ordem de construção

Cada fase deixa algo que já se pode experimentar na TV.

1. **Esqueleto** — opção no `config.ini` e na janela, `LauncherOverlay` em ecrã inteiro com blocos fixos de teste, navegação d-pad/stick, abrir com LB 1 s e fechar com B.
2. **Atalhos reais** — `ShortcutWatcher`, blocos com ícones, lançar sem elevação, secção "Novos".
3. **Organização** — secções, tamanhos, pastas, modo "mover", menu START, `launcher.json`.
4. **Capas** — Steam CDN, SteamGridDB, cache, "Mudar capa", campo da chave nas definições.
5. **Jogos** — `GameClassifier`, modo jogo automático, `GameSession`.
6. **Desinstalar** — `Uninstaller` + confirmação + progresso.
7. **Acabamentos** — fundo "hero" do jogo selecionado, animações, instalador (`SofaControl.iss`) atualizado.
