ThirdGear 1.9
A native Linux port for your own copy of Need for Speed III: Hot Pursuit.
Unofficial. Not affiliated with EA. Free.

WHAT YOU NEED
  Your own copy of Need for Speed III: Hot Pursuit for PC with Modern Patch v1.6.1 on it
  (a folder with nfs3.exe, fedata and gamedata). Other patch versions do not work.
  The patch is free: veg.by/en/projects/nfs3
  No Wine or Proton is used.

FIRST START
  1. Make ThirdGear.AppImage executable (right-click > Properties > Permissions).
  2. Start it and choose your game folder.
  3. ThirdGear now builds the Linux game from your copy. This takes one to a few minutes,
     happens once, and nothing leaves your PC. It needs about 250 MB free while it works.
  4. Press Play.

LAUNCHER
  Works with a mouse, the keyboard or a controller.
  M, or the top face button (Y), turns the music off and on. So does the speaker button.
  Graphics engine (Graphics and sound) chooses OpenGL or Vulkan. Glow, Colors, Contact
  shading, smooth Fog and headlights, Wet roads, Sun rays, Speed blur and Ray tracing need
  Vulkan; Ray tracing also a graphics card that can do it. If the
  game does not show with Vulkan, choose OpenGL again.
  Sharp menus draws the cars in the menus at your screen's resolution and makes text and buttons
  crisp. Everything stays the same size. It works with both engines.
  Supersampling is very heavy on the graphics card: 1.5x is about twice the work, 2x four times.
  If the game slows down, turn it off first.
  Texture packs: a pack is a folder in "ThirdGear Data/Textures". Choose it on the Texture packs
  page. To make one, switch on "Save the game's textures", drive, and copy what you want to change
  from "Saved from the game" into a folder of your own. Pictures may be PNG, JPG or TGA, any size up
  to 4096. The first 16 characters of a name say which texture it is; the rest is up to you. Share
  only pictures you made yourself: the game's own belong to EA.
  Cheats: "Unlock all cars and tracks" opens the bonus cars, the pursuit cars and Empire City
  while it is on. Your saves keep only what you really won.
  "Skip this launcher" (Graphics and sound) goes straight into the game. Press any button or
  key while it starts to get the launcher back.

CONTROLLER IN THE GAME (Xbox names)
  Left stick or D-pad  steer            RT / LT  gas / brake
  A  handbrake    Y / X  shift up / down    B  camera
  LB  horn        RB  reset car             Start  pause     Back  look behind
  D-pad up  lights         D-pad down  spike strip (as police)
  Back buttons: R4 shift up, L4 shift down, R5 lights, L5 horn. Change them in the launcher
  under Controllers. Everything else can be changed in the game's own Controls menu.
  Connect two controllers before starting for split screen.
  If a Steam Controller does not react, close Steam or start ThirdGear through Steam.

IN THE GAME
  Alt+Enter full screen        F11 FPS counter        F10 or right stick pressed in: next colors (Vulkan)

PLAYING TOGETHER
  Every PC needs ThirdGear, the same version, and its own copy of the game.
  1. Everybody opens Multiplayer in the launcher. Wait until all are listed there.
  2. Everybody starts the game and chooses Connect Players, then LAN and friends.
  3. One creates a game (Peer-to-Peer for two players, Client-Server for up to eight). It shows
     up in the others' list by itself; they join it and press Ready to Race.
  Over the internet: put both PCs on one Tailscale network (tailscale.com). ThirdGear finds them
  there. For another VPN, save the friend's address under Multiplayer, Add a friend.
  Firewalls are no problem on one network, as long as both PCs have the Multiplayer screen open,
  or LAN and friends in the game: each then counts as somebody the other has spoken to.
  Still nobody? Same network, not guest Wi-Fi? Same version? Then allow UDP ports 21799 to 21815
  on both PCs:
    ufw (CachyOS, Ubuntu, Mint):    sudo ufw allow 21799:21815/udp
    firewalld (Fedora, Bazzite):    sudo firewall-cmd --permanent --add-port=21799-21815/udp
                                    sudo firewall-cmd --reload
  While the launcher or the game runs, ThirdGear tells the PCs on your network the name you chose,
  your version, and whether you are in the game. "Others can find you" turns that off.
  The nfs3.xyz lobby is off: it is for its own web page only.

YOUR FILES
  The first start asks where they should go:
  - "ThirdGear Data" next to the AppImage: move the two together to take your game along.
  - ~/.local/share/ThirdGear: the usual place on Linux, hidden in your home folder.
  In it: Saves, Settings, Built Game and Logs. The launcher opens it under Graphics and sound,
  ThirdGear's files. Back up Saves and Settings; the rest can be made again.
  Files of version 1.0 and 1.1 are copied over the first time. The old folder (.home next to the
  AppImage, or ~/.local/share/NFS3) is left alone; delete it when you are happy.

UPDATES
  When the launcher opens it asks GitHub for a newer version and tells you if there is one.
  Nothing is installed without asking. Graphics and sound has the switch and "Check now".
  If a new version ever does not start: delete it and take ".old" off the old one's name.

IF SOMETHING GOES WRONG
  Game folder > Set up again builds the game anew.
  Logs in your ThirdGear folder: nfs3.log says what happened, setup.log is about the set-up.
