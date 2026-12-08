Scriptname TNAutoTest Hidden

; SkyrimPrefs.ini keeps these keys under [MAIN].
Bool Function DisableAutosaves() Global
    Utility.SetINIBool("bSaveOnTravel:MAIN", False)
    Utility.SetINIBool("bSaveOnWait:MAIN", False)
    Utility.SetINIBool("bSaveOnRest:MAIN", False)
    Return !Utility.GetINIBool("bSaveOnTravel:MAIN") && !Utility.GetINIBool("bSaveOnWait:MAIN") && !Utility.GetINIBool("bSaveOnRest:MAIN")
EndFunction

Bool Function MoveToRiverwood() Global
    ObjectReference marker = Game.GetFormFromFile(0x0162A4, "Skyrim.esm") as ObjectReference
    If marker == None
        Return False
    EndIf
    Game.GetPlayer().MoveTo(marker)
    Return True
EndFunction

Bool Function PrepareEquipment() Global
    Actor player = Game.GetPlayer()
    Weapon sword = Game.GetFormFromFile(0x012EB7, "Skyrim.esm") as Weapon
    Form lockpick = Game.GetFormFromFile(0x00000A, "Skyrim.esm")
    If sword == None || lockpick == None
        Return False
    EndIf
    If player.GetItemCount(sword) == 0
        player.AddItem(sword, 1, True)
    EndIf
    player.EquipItemEx(sword, player.EquipSlot_RightHand, False, False)
    player.AddItem(lockpick, 5, True)
    Return True
EndFunction

Bool Function CloseChestMenu(String menuName) Global
    If UI.IsMenuOpen(menuName)
        ; Tab is the default Exit/Back key for these menus.
        Input.TapKey(15)
    EndIf
    Return True
EndFunction

Bool Function QuestUnstarted() Global
    Quest trial = Game.GetFormFromFile(0x802, "TulliusNovelistTest.esp") as Quest
    Spell sender = Game.GetFormFromFile(0x801, "TulliusNovelistTest.esp") as Spell
    Return trial != None && sender != None && trial.IsStopped() && trial.GetStage() == 0 && !Game.GetPlayer().HasSpell(sender)
EndFunction

Bool Function ActivateChest(Bool locked) Global
    Actor player = Game.GetPlayer()
    Form base = Game.GetFormFromFile(0x0F8478, "Skyrim.esm")
    If base == None
        Return False
    EndIf
    ObjectReference chest = player.PlaceAtMe(base)
    If chest == None
        Return False
    EndIf
    Float offset = 96.0
    If locked
        offset = -96.0
    EndIf
    chest.MoveTo(player, offset, 0.0, 0.0)
    If locked
        chest.SetLockLevel(1)
        chest.Lock(True)
    EndIf
    If chest.IsLocked() != locked
        Return False
    EndIf
    chest.Activate(player, True)
    Return True
EndFunction

Bool Function AdvanceTime() Global
    GlobalVariable hour = Game.GetFormFromFile(0x000038, "Skyrim.esm") as GlobalVariable
    GlobalVariable days = Game.GetFormFromFile(0x000039, "Skyrim.esm") as GlobalVariable
    If hour == None || days == None
        Return False
    EndIf
    Float nextHour = hour.GetValue() + 2.0
    If nextHour >= 24.0
        nextHour -= 24.0
    EndIf
    days.SetValue(days.GetValue() + 2.0 / 24.0)
    hour.SetValue(nextHour)
    Return True
EndFunction

Bool Function ForceWeather(Int localId) Global
    Weather target = Game.GetFormFromFile(localId, "Skyrim.esm") as Weather
    If target == None
        Return False
    EndIf
    target.ForceActive(True)
    Return True
EndFunction

Bool Function GodMode(Bool enabled) Global
    Debug.SetGodMode(enabled)
    Return True
EndFunction

Bool Function Sneak() Global
    Game.GetPlayer().StartSneaking()
    Return True
EndFunction

Bool Function EquipSword(Bool equipped) Global
    Weapon sword = Game.GetFormFromFile(0x012EB7, "Skyrim.esm") as Weapon
    If sword == None
        Return False
    EndIf
    Actor player = Game.GetPlayer()
    If equipped
        player.EquipItemEx(sword, player.EquipSlot_RightHand, False, False)
    Else
        player.UnequipItemEx(sword, player.EquipSlot_RightHand)
    EndIf
    Return True
EndFunction

Bool Function AdvanceQuest() Global
    Quest trial = Game.GetFormFromFile(0x802, "TulliusNovelistTest.esp") as Quest
    If trial == None || !trial.Start() || !trial.SetStage(10)
        Return False
    EndIf
    trial.SetObjectiveDisplayed(10)
    Return trial.IsRunning() && trial.GetStage() == 10 && trial.IsObjectiveDisplayed(10)
EndFunction

Bool Function SendEvents() Global
    Spell sender = Game.GetFormFromFile(0x801, "TulliusNovelistTest.esp") as Spell
    If sender == None || Game.GetPlayer().HasSpell(sender)
        Return False
    EndIf
    Return Game.GetPlayer().AddSpell(sender, False)
EndFunction

Bool Function Travel(Int localId) Global
    ObjectReference marker = Game.GetFormFromFile(localId, "Skyrim.esm") as ObjectReference
    If marker == None
        Return False
    EndIf
    Game.FastTravel(marker)
    Return True
EndFunction

Bool Function SaveSlot(String slot) Global
    Game.SaveGame(slot)
    Return True
EndFunction
