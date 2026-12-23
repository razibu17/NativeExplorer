// User interface strings: NE_STR(Id, English, French).
// English is the reference text; French is its translation. Included by Lang.h (ids) and
// Lang.cpp (table), so both languages always have the same entries in the same order.
// Format strings must use the same printf specifiers, in the same order, in both languages.

// --- Errors and generic -------------------------------------------------------------------------
NE_STR(ErrorCodeFmt, L"Error %lu", L"Erreur %lu")
NE_STR(CannotOpenFolderFmt, L"Cannot open the folder: %s", L"Impossible d'ouvrir le dossier : %s")
NE_STR(ItemOne, L" item", L" élément")
NE_STR(ItemMany, L" items", L" éléments")

// --- Toolbar --------------------------------------------------------------------------------------
NE_STR(CuePath, L"Path", L"Chemin")
NE_STR(CueFilter, L"Filter the folder (*.jpg;*.png)", L"Filtrer le dossier (*.jpg;*.png)")
NE_STR(CueFilterRegex, L"Filter by regex", L"Filtrer par regex")
NE_STR(CueSearch, L"Search in subfolders", L"Rechercher dans les sous-dossiers")
NE_STR(CueSearchRegex, L"Regex in subfolders", L"Regex dans les sous-dossiers")
NE_STR(BtnSubfolders, L"Subfolders", L"Sous-dossiers")
NE_STR(TipBack, L"Back (Alt+Left)", L"Précédent (Alt+Gauche)")
NE_STR(TipForward, L"Forward (Alt+Right)", L"Suivant (Alt+Droite)")
NE_STR(TipUp, L"Parent folder (Alt+Up)", L"Dossier parent (Alt+Haut)")
NE_STR(TipRefresh, L"Refresh (F5)", L"Actualiser (F5)")
NE_STR(TipTree, L"Folder tree (Ctrl+Shift+E)", L"Arborescence des dossiers (Ctrl+Maj+E)")
NE_STR(TipView, L"View mode (Ctrl+mouse wheel)", L"Mode d'affichage (Ctrl+molette)")
NE_STR(TipText, L"Text size (Ctrl+Plus, Ctrl+Minus, Ctrl+0)", L"Taille du texte (Ctrl+Plus, Ctrl+Moins, Ctrl+0)")
NE_STR(TipDual, L"Dual pane (F9)", L"Double panneau (F9)")
NE_STR(TipPreview, L"Preview pane (Alt+P)", L"Volet d'aperçu (Alt+P)")
NE_STR(TipRecursive, L"Also search subfolders (Ctrl+Shift+F)", L"Rechercher aussi dans les sous-dossiers (Ctrl+Maj+F)")
NE_STR(TipRegex, L"Regular expressions (Ctrl+Shift+R)", L"Expressions régulières (Ctrl+Maj+R)")
NE_STR(TipDriveLeft, L"Left pane drive (Alt+F1)", L"Lecteur du panneau gauche (Alt+F1)")
NE_STR(TipDriveRight, L"Right pane drive (Alt+F2)", L"Lecteur du panneau droit (Alt+F2)")

NE_STR(QuickViewArchive, L"No preview inside an archive", L"Pas d'aperçu dans une archive")
NE_STR(RecentClear, L"Clear the list", L"Effacer la liste")
NE_STR(NoSubfolders, L"No subfolders", L"Aucun sous-dossier")

// --- View modes -----------------------------------------------------------------------------------
NE_STR(ViewPhotos, L"Photos", L"Photos")
NE_STR(ViewExtraLarge, L"Extra large icons", L"Très grandes icônes")
NE_STR(ViewLarge, L"Large icons", L"Grandes icônes")
NE_STR(ViewMedium, L"Medium icons", L"Icônes moyennes")
NE_STR(ViewSmall, L"Small icons", L"Petites icônes")
NE_STR(ViewList, L"List", L"Liste")
NE_STR(ViewDetails, L"Details", L"Détails")
NE_STR(ViewForAllFmt, L"Use this view for all folders?\n\nThe views of %zu folder(s) that have their own will be forgotten.",
       L"Utiliser cet affichage pour tous les dossiers ?\n\nL'affichage propre à %zu dossier(s) sera oublié.")
NE_STR(ViewForAllDone, L"This view is now used for all folders", L"Cet affichage est maintenant utilisé pour tous les dossiers")

// --- List columns ---------------------------------------------------------------------------------
NE_STR(ColName, L"Name", L"Nom")
NE_STR(ColModified, L"Date modified", L"Modifié le")
NE_STR(ColType, L"Type", L"Type")
NE_STR(ColSize, L"Size", L"Taille")
NE_STR(ColDimensions, L"Dimensions", L"Dimensions")
NE_STR(ColDuration, L"Length", L"Durée")
NE_STR(ColumnAuto, L"Automatic (folders with pictures or videos)", L"Automatique (dossiers avec images ou vidéos)")
NE_STR(ColumnShow, L"Always show", L"Toujours afficher")
NE_STR(ColumnHide, L"Never show", L"Ne jamais afficher")
NE_STR(ColCreated, L"Date created", L"Créé le")
NE_STR(ColAttributes, L"Attributes", L"Attributs")
NE_STR(ColFolder, L"Folder", L"Dossier")

// --- Tree -----------------------------------------------------------------------------------------
NE_STR(TreeFavorites, L"Favorites", L"Favoris")
NE_STR(TreeThisPC, L"This PC", L"Ce PC")
NE_STR(FavHome, L"Home", L"Dossier personnel")
NE_STR(FavDesktop, L"Desktop", L"Bureau")
NE_STR(FavDownloads, L"Downloads", L"Téléchargements")
NE_STR(FavDocuments, L"Documents", L"Documents")
NE_STR(FavPictures, L"Pictures", L"Images")
NE_STR(FavMusic, L"Music", L"Musique")
NE_STR(FavVideos, L"Videos", L"Vidéos")
NE_STR(FavAdd, L"Add to favorites", L"Ajouter aux favoris")
NE_STR(FavRemove, L"Remove from favorites", L"Retirer des favoris")
NE_STR(FavUp, L"Move up", L"Monter")
NE_STR(FavDown, L"Move down", L"Descendre")
NE_STR(FavAddedFmt, L"Added to favorites: %s", L"Ajouté aux favoris : %s")
NE_STR(Loading, L"Loading…", L"Chargement…")

// --- Window title and status bar ------------------------------------------------------------------
NE_STR(TitleSearchFmt, L"Search: %s", L"Recherche : %s")
NE_STR(StatusOpeningFmt, L"Opening %s…", L"Ouverture de %s…")
NE_STR(StatusItemsFmt, L"%d item(s)  (%d folder(s), %d file(s), %s)", L"%d élément(s)  (%d dossier(s), %d fichier(s), %s)")
NE_STR(StatusSelectedFmt, L"   —   %zu selected", L"   —   %zu sélectionné(s)")
NE_STR(StatusSearchingFmt, L"Searching for “%.80s”…  %llu found, %llu folder(s) scanned",
       L"Recherche de « %.80s »…  %llu trouvé(s), %llu dossier(s) parcouru(s)")
NE_STR(StatusSearchDoneFmt, L"%llu result(s) for “%.80s” in %llu folder(s)%s",
       L"%llu résultat(s) pour « %.80s » dans %llu dossier(s)%s")
NE_STR(StatusLimitReached, L" — 50,000 limit reached", L" — limite de 50 000 atteinte")
NE_STR(StatusFilterFmt, L"Filter: “%s”   (Esc to clear)", L"Filtre : « %s »   (Échap pour effacer)")
NE_STR(StatusFilterRegexFmt, L"Filter (regex): “%s”   (Esc to clear)", L"Filtre (regex) : « %s »   (Échap pour effacer)")
NE_STR(StatusFreeFmt, L"Free: %s of %s", L"Libre : %s sur %s")
NE_STR(OpsRunningOneFmt, L"%d operation in progress", L"%d opération en cours")
NE_STR(OpsRunningManyFmt, L"%d operations in progress", L"%d opérations en cours")

// --- Navigation -----------------------------------------------------------------------------------
NE_STR(DriveNotReadyFmt, L"Drive %s not ready (no media inserted?)", L"Lecteur %s non prêt (aucun support inséré ?)")
NE_STR(NotFoundFmt, L"Not found: %s — %s", L"Introuvable : %s — %s")
NE_STR(FolderGoneFmt, L"“%s” no longer exists: nearest folder opened", L"« %s » n'existe plus : dossier le plus proche ouvert")

// --- Panes: compare and synchronize ---------------------------------------------------------------
NE_STR(NeedTwoPanes, L"Open the second pane first (F9)", L"Ouvrez d'abord le second panneau (F9)")
NE_STR(NeedTwoFolders, L"Both panes must show a folder (not an archive or search results)",
       L"Les deux panneaux doivent afficher un dossier (ni archive, ni résultats de recherche)")
NE_STR(CompareSameFolder, L"Both panes show the same folder", L"Les deux panneaux affichent le même dossier")
NE_STR(CompareNested, L"One of the folders is inside the other: they cannot be synchronized",
       L"L'un des dossiers est dans l'autre : impossible de les synchroniser")
NE_STR(CompareResultFmt, L"Newer, missing on the other side or different: %zu file(s) on the left, %zu on the right",
       L"Plus récents, absents de l'autre côté ou différents : %zu fichier(s) à gauche, %zu à droite")
NE_STR(CompareIdentical, L"The files of both folders have the same names, sizes and dates",
       L"Les fichiers des deux dossiers ont les mêmes noms, tailles et dates")
NE_STR(SyncTitle, L"Synchronize folders - Native Explorer", L"Synchroniser les dossiers - Native Explorer")
NE_STR(SyncContent, L"Compare content", L"Comparer le contenu")
NE_STR(SyncMirror, L"Mirror (right = left)", L"Miroir (droite = gauche)")
NE_STR(SyncShowSame, L"Show identical files", L"Afficher les fichiers identiques")
NE_STR(SyncLeftSize, L"Size (left)", L"Taille (gauche)")
NE_STR(SyncLeftDate, L"Date (left)", L"Date (gauche)")
NE_STR(SyncAction, L"Action", L"Action")
NE_STR(SyncRightSize, L"Size (right)", L"Taille (droite)")
NE_STR(SyncRightDate, L"Date (right)", L"Date (droite)")
NE_STR(SyncCompare, L"Compare", L"Comparer")
NE_STR(SyncRun, L"Synchronize…", L"Synchroniser…")
NE_STR(SyncDeleteLeft, L"Delete left", L"Supprimer à gauche")
NE_STR(SyncDeleteRight, L"Delete right", L"Supprimer à droite")
NE_STR(SyncBlocked, L"(link or folder)", L"(lien ou dossier)")
NE_STR(SyncLink, L"Link", L"Lien")
NE_STR(SyncScanningFmt, L"Comparing…  %llu item(s)", L"Comparaison…  %llu élément(s)")
NE_STR(SyncRunning, L"Synchronization in progress…", L"Synchronisation en cours…")
NE_STR(SyncIdentical, L"The folders are identical", L"Les dossiers sont identiques")
NE_STR(SyncCountsFmt, L"New: %zu   Replaced: %zu   Deleted: %zu   (%s to copy)",
       L"Nouveaux : %zu   Remplacés : %zu   Supprimés : %zu   (%s à copier)")
NE_STR(SyncUnreadFmt, L"%zu folder(s) could not be read and are left out", L"%zu dossier(s) illisible(s), laissé(s) de côté")
NE_STR(SyncConfirmFmt, L"New files to copy: %zu\nFiles to replace: %zu\nFiles to delete: %zu\nTotal to copy: %s",
       L"Nouveaux fichiers à copier : %zu\nFichiers à remplacer : %zu\nFichiers à supprimer : %zu\nTotal à copier : %s")
NE_STR(SyncAsk, L"Synchronize?", L"Synchroniser ?")
NE_STR(SyncNewerFmt, L"Warning: %zu file(s) will be replaced by an OLDER version.",
       L"Attention : %zu fichier(s) seront remplacés par une version PLUS ANCIENNE.")
NE_STR(SyncNoUndo, L"Ctrl+Z cannot bring back the replaced files. Windows asks before replacing them.",
       L"Ctrl+Z ne peut pas rétablir les fichiers remplacés. Windows demande confirmation avant de les remplacer.")
NE_STR(SyncRemoveNote, L"Deleted files go to the Recycle Bin. On a drive without one, Windows asks before deleting them for good.",
       L"Les fichiers supprimés vont dans la Corbeille. Sur un lecteur sans Corbeille, Windows demande avant de les supprimer définitivement.")
NE_STR(SyncChangedFmt, L"%zu file(s) changed since the comparison and were skipped.",
       L"%zu fichier(s) modifié(s) depuis la comparaison ont été ignoré(s).")
NE_STR(SyncNotRemovedFmt, L"%zu file(s) were not deleted, because not every copy was done.",
       L"%zu fichier(s) n'ont pas été supprimé(s), car toutes les copies n'ont pas été faites.")

// --- Drive dropdown -------------------------------------------------------------------------------
NE_STR(DriveNoMedia, L"no media", L"aucun support")
NE_STR(DriveFreeFmt, L"%s free of %s", L"%s libres sur %s")
NE_STR(NetworkDriveFmt, L"Network Drive (%s)", L"Lecteur réseau (%s)")

// --- Context menus --------------------------------------------------------------------------------
NE_STR(MenuSlow, L"The Windows menu does not answer (a menu extension of another program?): here is the basic menu.",
       L"Le menu de Windows ne répond pas (une extension d'un autre programme ?) : voici le menu de base.")
NE_STR(MenuCrashed, L"The Windows menu has crashed (a menu extension of another program?): here is the basic menu.",
       L"Le menu de Windows s'est arrêté (une extension d'un autre programme ?) : voici le menu de base.")
NE_STR(MenuWaitWindows, L"Windows menu (wait for it)", L"Menu de Windows (attendre)")
NE_STR(MenuPaste, L"Paste", L"Coller")
NE_STR(MenuNewFolder, L"New folder", L"Nouveau dossier")
NE_STR(SelectionChanged, L"The selection has changed: nothing was done.", L"La sélection a changé : rien n'a été fait.")
NE_STR(MenuOpenNewTab, L"Open in new tab", L"Ouvrir dans un nouvel onglet")
NE_STR(MenuOpenOtherPane, L"Open in the other pane", L"Ouvrir dans l'autre panneau")
NE_STR(MenuOpenLocation, L"Open file location", L"Ouvrir l'emplacement")
NE_STR(MenuComputeSize, L"Calculate size", L"Calculer la taille")
NE_STR(MenuOpen, L"Open", L"Ouvrir")
NE_STR(MenuCut, L"Cut", L"Couper")
NE_STR(MenuCopy, L"Copy", L"Copier")
NE_STR(MenuDelete, L"Delete", L"Supprimer")
NE_STR(MenuRename, L"Rename", L"Renommer")
NE_STR(MenuDeleteFmt, L"Delete (%zu items)", L"Supprimer (%zu éléments)")
NE_STR(MenuCopyPath, L"Copy path", L"Copier le chemin")
NE_STR(MenuProperties, L"Properties", L"Propriétés")

NE_STR(MenuEditPlus, L"Edit with Notepad++", L"Modifier avec Notepad++")
NE_STR(MenuEditNotepad, L"Edit with Notepad", L"Modifier avec le Bloc-notes")
NE_STR(MenuHash, L"SHA-256 / SHA-512…", L"SHA-256 / SHA-512…")
NE_STR(EditorFailed, L"The text editor could not be started", L"Impossible de démarrer l'éditeur de texte")

// --- Archives -------------------------------------------------------------------------------------
NE_STR(ArcNeeds7Zip, L"Opening archives here requires 7-Zip (64-bit)", L"L'ouverture des archives ici nécessite 7-Zip (64 bits)")
NE_STR(ArcWrongPassword, L"Password missing or incorrect", L"Mot de passe absent ou incorrect")
NE_STR(ArcDamaged, L"The archive is damaged, or its content does not match its extension",
       L"L'archive est endommagée, ou son contenu ne correspond pas à son extension")
NE_STR(ArcUnsupported, L"This type of archive is not supported", L"Ce type d'archive n'est pas pris en charge")
NE_STR(ArcRunsCode, L"Warning: this archive tries to run code on your computer, as hostile archives do. It was not opened, and nothing was run",
       L"Attention : cette archive tente d'exécuter du code sur votre ordinateur, comme le font les archives hostiles. Elle n'a pas été ouverte, et rien n'a été exécuté")
NE_STR(ArcReaderStopped, L"The archive reader stopped unexpectedly: the archive may be damaged or hostile",
       L"Le lecteur d'archives s'est arrêté de façon inattendue : l'archive est peut-être endommagée ou hostile")
NE_STR(ArcNoSandbox, L"The archive was not opened: the protected process that reads archives could not start",
       L"L'archive n'a pas été ouverte : le processus protégé qui lit les archives n'a pas pu démarrer")
NE_STR(ArcRpaTypeFmt, L"Ren'Py archive: %s", L"Archive Ren'Py : %s")
NE_STR(ArcRpaUnknown, L"Ren'Py archive: unknown type", L"Archive Ren'Py : type inconnu")
NE_STR(ArcOpenRiskFmt,
       L"Open “%s”?\n\nIt comes from an archive, and this type of file may run a program on your computer. "
       L"Open it only if you trust the source of the archive.",
       L"Ouvrir « %s » ?\n\nIl provient d'une archive, et ce type de fichier peut exécuter un programme sur votre "
       L"ordinateur. Ne l'ouvrez que si vous faites confiance à la source de l'archive.")
NE_STR(ArcReadOnly, L"Not available inside an archive: extract the files first",
       L"Indisponible dans une archive : extrayez d'abord les fichiers")
NE_STR(ArcListCutFmt, L"Only the first %zu entries of the archive are shown",
       L"Seules les %zu premières entrées de l'archive sont affichées")
NE_STR(ArcSkippedFmt, L"%zu entries were left out (unsafe name, duplicate or link).",
       L"%zu entrées ont été ignorées (nom dangereux, doublon ou lien).")
NE_STR(ArcMenu, L"Archive", L"Archive")
NE_STR(ArcExtractHere, L"Extract here", L"Extraire ici")
NE_STR(ArcExtractToFmt, L"Extract to “%s\\”", L"Extraire vers « %s\\ »")
NE_STR(ArcExtractEach, L"Extract each to its own folder", L"Extraire chacune dans son dossier")
NE_STR(ArcExtractPane, L"Extract to the other pane", L"Extraire vers l'autre panneau")
NE_STR(ArcExtractChoose, L"Extract to…", L"Extraire vers…")
NE_STR(ArcCompressFmt, L"Compress to “%s”", L"Compresser vers « %s »")
NE_STR(ArcDialog7Zip, L"Compress with 7-Zip…", L"Compresser avec 7-Zip…")
NE_STR(ArcDialogWinRar, L"Compress with WinRAR…", L"Compresser avec WinRAR…")
NE_STR(ArcDefaultName, L"Archive", L"Archive")
NE_STR(VerCheckAsk,
       L"Check once a week whether your 7-Zip and WinRAR are up to date?\n\n"
       L"They open files that can come from anywhere: an outdated version can be a security risk.\n\n"
       L"The check contacts GitHub, at most once a week, when you use an archive. No file name or "
       L"personal information is sent; GitHub sees your IP address, like any website.\n\n"
       L"You can change this in the \"?\" menu.",
       L"Vérifier une fois par semaine si vos programmes 7-Zip et WinRAR sont à jour ?\n\n"
       L"Ils ouvrent des fichiers de toutes provenances : une version ancienne peut être un risque de sécurité.\n\n"
       L"La vérification contacte GitHub, au plus une fois par semaine, quand vous utilisez une archive. "
       L"Aucun nom de fichier ni aucune information personnelle n'est envoyé ; GitHub voit votre adresse IP, "
       L"comme tout site web.\n\n"
       L"Ce choix se change dans le menu « ? ».")
NE_STR(VerCheckRunning, L"Checking versions…", L"Vérification des versions…")
NE_STR(VerCheckNone, L"Neither 7-Zip nor WinRAR is installed", L"Ni 7-Zip ni WinRAR n'est installé")
NE_STR(VerCheckOkFmt, L"Up to date: %s", L"À jour : %s")
NE_STR(VerCheckFailed, L"Could not check the latest versions", L"Impossible de vérifier les dernières versions")
NE_STR(VerCheckOldFmt, L"%s %s is available (installed: %s)", L"%s %s est disponible (version installée : %s)")
NE_STR(VerCheckOldDetail,
       L"Updating is recommended: archives can come from anywhere.",
       L"La mise à jour est recommandée : les archives peuvent venir de n'importe où.")
NE_STR(VerCheckWinRarNote,
       L"Translated versions of WinRAR can come out later than the English one.",
       L"Les versions traduites de WinRAR peuvent sortir après la version anglaise.")
NE_STR(VerCheckOpen7Zip, L"Open 7-zip.org", L"Ouvrir 7-zip.org")
NE_STR(VerCheckOpenWinRar, L"Open rarlab.com", L"Ouvrir rarlab.com")
NE_STR(VerCheckLater, L"Later", L"Plus tard")
NE_STR(ArcJobExtractFmt, L"Extracting %s", L"Extraction de %s")
NE_STR(ArcJobCreateFmt, L"Creating %s", L"Création de %s")
NE_STR(ArcJobCancelling, L"Cancelling…", L"Annulation…")
NE_STR(ArcToolFailed, L"The external program reported an error: nothing was extracted or created",
       L"Le programme externe a signalé une erreur : rien n'a été extrait ni créé")
NE_STR(PwdTitle, L"Password", L"Mot de passe")
NE_STR(PwdAskFmt, L"%s is protected by a password.", L"%s est protégé par un mot de passe.")
NE_STR(PwdWrong, L"Incorrect password. Try again.", L"Mot de passe incorrect. Réessayez.")
NE_STR(BtnOk, L"OK", L"OK")

// --- Secondary windows ----------------------------------------------------------------------------
NE_STR(BtnCancel, L"Cancel", L"Annuler")
NE_STR(BtnClose, L"Close", L"Fermer")
NE_STR(HashTitle, L"SHA-256 / SHA-512 - Native Explorer", L"SHA-256 / SHA-512 - Native Explorer")
NE_STR(HashCopy256, L"Copy SHA-256", L"Copier SHA-256")
NE_STR(HashCopy512, L"Copy SHA-512", L"Copier SHA-512")
NE_STR(HashCopyAll, L"Copy all", L"Tout copier")
NE_STR(HashFailedFmt, L"Cannot read the file: %s", L"Impossible de lire le fichier : %s")

// --- Undo -----------------------------------------------------------------------------------------
NE_STR(UndoMenu, L"Undo\tCtrl+Z", L"Annuler\tCtrl+Z")
NE_STR(UndoMenuFmt, L"Undo %s\tCtrl+Z", L"Annuler %s\tCtrl+Z")
NE_STR(UndoLabelCopyFmt, L"copy of %s", L"la copie de %s")
NE_STR(UndoLabelMoveFmt, L"move of %s", L"le déplacement de %s")
NE_STR(UndoLabelDeleteFmt, L"deletion of %s", L"la suppression de %s")
NE_STR(UndoLabelRenameManyFmt, L"rename of %s", L"le renommage de %s")
NE_STR(UndoLabelRenameFmt, L"rename of “%s”", L"le renommage de « %s »")
NE_STR(UndoLabelExtractFmt, L"extraction of %s", L"l'extraction de %s")
NE_STR(UndoLabelCompressFmt, L"creation of “%s”", L"la création de « %s »")
NE_STR(UndoTitle, L"Undo", L"Annuler")
NE_STR(UndoCopyConfirmFmt, L"Undo %s?\n\n%zu item(s) created by this operation will be moved to the Recycle Bin.",
       L"Annuler %s ?\n\n%zu élément(s) créé(s) par cette opération seront placés dans la Corbeille.")
NE_STR(NothingToUndo, L"Nothing to undo", L"Rien à annuler")
NE_STR(UndoCopiesGone, L"The created items no longer exist: nothing to undo",
       L"Les éléments créés n'existent plus : rien à annuler")

// --- File operations ------------------------------------------------------------------------------
NE_STR(CloseWhileRunningFmt,
       L"%d file operation(s) in progress.\n\nThe window will close automatically once the operations are finished.\n"
       L"Close when the operations finish?",
       L"%d opération(s) sur des fichiers en cours.\n\nLa fenêtre sera fermée automatiquement une fois les opérations "
       L"terminées.\nFermer à la fin des opérations ?")
NE_STR(ShutdownReason, L"Native Explorer: file copy or move in progress",
       L"Native Explorer : copie ou déplacement de fichiers en cours")
NE_STR(OpStartFailed, L"Cannot start the operation (insufficient resources).",
       L"Impossible de démarrer l'opération (ressources insuffisantes).")
NE_STR(OpInterrupted, L"Operation interrupted", L"Opération interrompue")
NE_STR(OpFailedFmt, L"Operation failed (code 0x%08X)", L"Échec de l'opération (code 0x%08X)")
NE_STR(OpenManyFmt, L"Open %zu items?", L"Ouvrir %zu éléments ?")
NE_STR(BatchTitleFmt, L"Rename %zu items", L"Renommer %zu éléments")
NE_STR(BatchFind, L"Find:", L"Rechercher :")
NE_STR(BatchReplace, L"Replace with:", L"Remplacer par :")
NE_STR(BatchRegex, L"Regular expression", L"Expression régulière")
NE_STR(BatchMatchCase, L"Match case", L"Respecter la casse")
NE_STR(BatchPattern, L"New name:", L"Nouveau nom :")
NE_STR(BatchStart, L"First number:", L"Premier numéro :")
NE_STR(BatchCase, L"Letters:", L"Lettres :")
NE_STR(BatchCaseKeep, L"Unchanged", L"Inchangées")
NE_STR(BatchCaseLower, L"lowercase", L"minuscules")
NE_STR(BatchCaseUpper, L"UPPERCASE", L"MAJUSCULES")
NE_STR(BatchCaseTitle, L"First Letters", L"Premières Lettres")
NE_STR(BatchExtension, L"Extension too", L"Extension aussi")
NE_STR(BatchHint, L"<name> name    <n> number    <n:3> number with 3 digits    <date> date modified",
       L"<name> nom    <n> numéro    <n:3> numéro à 3 chiffres    <date> date de modification")
NE_STR(BatchNewName, L"New name", L"Nouveau nom")
NE_STR(BatchProblem, L"Problem", L"Problème")
NE_STR(BatchInvalid, L"not allowed", L"non autorisé")
NE_STR(BatchDuplicate, L"used twice", L"en double")
NE_STR(BatchTaken, L"already exists", L"existe déjà")
NE_STR(BatchReading, L"Reading the existing names…", L"Lecture des noms existants…")
NE_STR(BatchCountFmt, L"%zu to rename", L"%zu à renommer")
NE_STR(BatchProblemsFmt, L"%zu to rename, %zu with a problem", L"%zu à renommer, %zu avec un problème")
NE_STR(BatchRunning, L"Renaming…", L"Renommage en cours…")
NE_STR(BatchRun, L"Rename", L"Renommer")
NE_STR(BatchSkippedFmt, L"%zu item(s) could not be renamed and kept their name.",
       L"%zu élément(s) n'ont pas pu être renommés et ont gardé leur nom.")
NE_STR(RenameTitle, L"Rename", L"Renommer")
NE_STR(RenameInvalid,
       L"Invalid name.\n\nA file name cannot contain any of the following characters:\n"
       L"\\ / : * ? \" < > |\nand cannot end with a space or a period.",
       L"Nom invalide.\n\nUn nom de fichier ne peut pas contenir les caractères suivants :\n"
       L"\\ / : * ? \" < > |\net ne peut pas se terminer par un espace ou un point.")
NE_STR(NewFolder, L"New folder", L"Nouveau dossier")
NE_STR(NewFolderNumberedFmt, L"New folder (%d)", L"Nouveau dossier (%d)")

// --- Search errors --------------------------------------------------------------------------------
NE_STR(ErrRegexFmt, L"Invalid regular expression: %s", L"Expression régulière invalide : %s")
NE_STR(ErrExtEmpty, L"The ext: option has no extension (example: ext:pdf or ext:jpg,png)",
       L"Option ext: sans extension (exemple : ext:pdf ou ext:jpg,png)")
NE_STR(ErrSizeFmt, L"Invalid size: “%s” (examples: size:>100MB, size:1MB-1GB, size:empty)",
       L"Taille invalide : « %s » (exemples : taille:>100Mo, taille:1Mo-1Go, taille:vide)")

NE_STR(ErrDateFmt, L"Invalid date: “%s” (examples: date:today, date:7d, date:2026-12, date:>2026-01-31)",
       L"Date invalide : « %s » (exemples : date:hier, date:7j, date:2026-12, date:>2026-01-31)")

// --- Preview pane ---------------------------------------------------------------------------------
NE_STR(PreviewSelect, L"Select a file to preview", L"Sélectionnez un fichier pour l'aperçu")
NE_STR(PreviewFolder, L"Folder", L"Dossier")
NE_STR(PreviewInternet, L"Preview disabled: file from the Internet", L"Aperçu désactivé : fichier provenant d'Internet")
NE_STR(PreviewNoWebp,
       L"Windows needs the free \"WebP Image Extensions\" from the Microsoft Store to show WebP pictures",
       L"Windows a besoin de l'extension gratuite « Extensions d'images WebP » du Microsoft Store pour afficher les images WebP")
NE_STR(PreviewNoPlayer,
       L"Windows needs the free \"Media Feature Pack\" to play videos",
       L"Windows a besoin du « Media Feature Pack » gratuit pour lire les vidéos")
NE_STR(PreviewNoVideo, L"Windows cannot play this file: no picture in it, unsupported format or damaged file",
       L"Windows ne peut pas lire ce fichier : pas d'image, format non pris en charge ou fichier abîmé")
NE_STR(PreviewNoSound, L"No sound: Windows cannot play it (often Dolby or DTS)",
       L"Pas de son : Windows ne sait pas le lire (souvent Dolby ou DTS)")
NE_STR(PreviewOnline, L"Video available online only: open it to download it",
       L"Vidéo disponible en ligne uniquement : ouvrez-la pour la télécharger")
NE_STR(PreviewNone, L"No preview for this file type", L"Pas d'aperçu pour ce type de fichier")
NE_STR(PreviewTooLarge, L"File too large for text preview", L"Fichier trop volumineux pour l'aperçu texte")
NE_STR(PreviewBinary, L"Binary file", L"Fichier binaire")

// --- Sizes ----------------------------------------------------------------------------------------
NE_STR(SizeBytesFmt, L"%llu bytes", L"%llu o")
NE_STR(SizeKBFmt, L"%.1f KB", L"%.1f Ko")
NE_STR(SizeMBFmt, L"%.1f MB", L"%.1f Mo")
NE_STR(SizeGBFmt, L"%.2f GB", L"%.2f Go")

// --- Help -----------------------------------------------------------------------------------------
NE_STR(HelpShortcutsTitle, L"Keyboard shortcuts", L"Raccourcis clavier")
NE_STR(HelpShortcuts,
       L"NAVIGATION\n"
       L"Alt+Left / Alt+Right\tBack / Forward\n"
       L"Alt+Up, Backspace\tParent folder\n"
       L"Ctrl+L, Alt+D\t\tAddress bar\n"
       L"Alt+F1 / Alt+F2\t\tLeft / right pane drive\n"
       L"F5\t\t\tRefresh\n\n"
       L"TABS AND PANES\n"
       L"Ctrl+T / Ctrl+W\t\tNew tab / Close tab\n"
       L"Ctrl+Shift+T\t\tReopen closed tab\n"
       L"Ctrl+Tab, Ctrl+Shift+Tab\tNext / previous tab\n"
       L"F9\t\t\tDual pane\n"
       L"Tab\t\t\tSwitch pane\n"
       L"Ctrl+U\t\t\tSwap panes\n"
       L"Ctrl+Shift+O\t\tSame folder in the other pane\n"
       L"Shift+F2 / Ctrl+Shift+Y\tCompare / synchronize folders\n"
       L"Ctrl+Shift+E\t\tFolder tree\n"
       L"Alt+P\t\t\tPreview pane\n\n"
       L"FILES\n"
       L"Ctrl+C / Ctrl+X / Ctrl+V\tCopy / Cut / Paste\n"
       L"Ctrl+Z\t\t\tUndo the last operation\n"
       L"F6 / Shift+F6\t\tCopy / Move to the other pane\n"
       L"F2\t\t\tRename, batch rename\n"
       L"Space\t\t\tLarge preview (Esc: close)\n"
       L"F4\t\t\tEdit (Notepad++ or Notepad)\n"
       L"Del / Shift+Del\t\tRecycle Bin / Delete permanently\n"
       L"Ctrl+Shift+N\t\tNew folder\n"
       L"Ctrl+Shift+C\t\tCopy path\n"
       L"Ctrl+Shift+S\t\tCalculate folder sizes\n"
       L"Alt+Enter\t\tProperties\n\n"
       L"SEARCH AND VIEW\n"
       L"Ctrl+F, Ctrl+E\t\tFilter the folder\n"
       L"Ctrl+Shift+F\t\tSearch in subfolders\n"
       L"Ctrl+Shift+R\t\tRegular expressions\n"
       L"Esc\t\t\tStop / clear the search\n"
       L"Ctrl+H\t\t\tHidden files\n"
       L"Ctrl+Shift+0\t\tPhotos view\n"
       L"Ctrl+Shift+1 … 6\t\tOther views\n"
       L"Ctrl+wheel\t\tIcon or photo size, view\n"
       L"Ctrl+Plus / Ctrl+Minus / Ctrl+0\tLarger / smaller / normal text\n"
       L"F1\t\t\tThis help",
       L"NAVIGATION\n"
       L"Alt+Gauche / Alt+Droite\tPrécédent / Suivant\n"
       L"Alt+Haut, Retour arrière\tDossier parent\n"
       L"Ctrl+L, Alt+D\t\tBarre d'adresse\n"
       L"Alt+F1 / Alt+F2\t\tLecteur du panneau gauche / droit\n"
       L"F5\t\t\tActualiser\n\n"
       L"ONGLETS ET PANNEAUX\n"
       L"Ctrl+T / Ctrl+W\t\tNouvel onglet / Fermer l'onglet\n"
       L"Ctrl+Maj+T\t\tRouvrir l'onglet fermé\n"
       L"Ctrl+Tab, Ctrl+Maj+Tab\tOnglet suivant / précédent\n"
       L"F9\t\t\tDouble panneau\n"
       L"Tab\t\t\tChanger de panneau\n"
       L"Ctrl+U\t\t\tÉchanger les panneaux\n"
       L"Ctrl+Maj+O\t\tMême dossier dans l'autre panneau\n"
       L"Maj+F2 / Ctrl+Maj+Y\tComparer / synchroniser les dossiers\n"
       L"Ctrl+Maj+E\t\tArborescence\n"
       L"Alt+P\t\t\tVolet d'aperçu\n\n"
       L"FICHIERS\n"
       L"Ctrl+C / Ctrl+X / Ctrl+V\tCopier / Couper / Coller\n"
       L"Ctrl+Z\t\t\tAnnuler la dernière opération\n"
       L"F6 / Maj+F6\t\tCopier / Déplacer vers l'autre panneau\n"
       L"F2\t\t\tRenommer, même en série\n"
       L"Espace\t\t\tGrand aperçu (Échap : fermer)\n"
       L"F4\t\t\tModifier (Notepad++ ou Bloc-notes)\n"
       L"Suppr / Maj+Suppr\tCorbeille / Suppression définitive\n"
       L"Ctrl+Maj+N\t\tNouveau dossier\n"
       L"Ctrl+Maj+C\t\tCopier le chemin\n"
       L"Ctrl+Maj+S\t\tCalculer la taille des dossiers\n"
       L"Alt+Entrée\t\tPropriétés\n\n"
       L"RECHERCHE ET AFFICHAGE\n"
       L"Ctrl+F, Ctrl+E\t\tFiltrer le dossier\n"
       L"Ctrl+Maj+F\t\tRecherche dans les sous-dossiers\n"
       L"Ctrl+Maj+R\t\tExpressions régulières\n"
       L"Échap\t\t\tArrêter / effacer la recherche\n"
       L"Ctrl+H\t\t\tFichiers cachés\n"
       L"Ctrl+Maj+0\t\tAffichage Photos\n"
       L"Ctrl+Maj+1 … 6\t\tAutres affichages\n"
       L"Ctrl+molette\t\tTaille des images, affichage\n"
       L"Ctrl+Plus / Ctrl+Moins / Ctrl+0\tTexte plus grand / plus petit / normal\n"
       L"F1\t\t\tCette aide")
NE_STR(HelpSearchTitle, L"Search syntax", L"Syntaxe de recherche")
NE_STR(HelpSearch,
       L"The search box filters the current folder. With \"Subfolders\", the search walks the whole "
       L"tree in the background (50,000 results at most).\n\n"
       L"NORMAL MODE\n"
       L"report\t\tnames containing \"report\"\n"
       L"*.pdf\t\tnames ending in .pdf\n"
       L"photo??.jpg\t? = any single character\n"
       L"*.jpg;*.png\tseveral patterns separated by \";\"\n\n"
       L"ITEM TYPE (prefix, both modes)\n"
       L"file:report\tfiles only (French alias: \"fichier:\")\n"
       L"dir:photo*\tfolders only (French alias: \"dossier:\")\n"
       L"dir:\t\tall folders\n\n"
       L"OPTIONS (anywhere, can be combined)\n"
       L"ext:pdf\t\textension (several: ext:jpg,png)\n"
       L"size:>100MB\tlarger than 100 MB (also <, >=, <=)\n"
       L"size:1MB-1GB\tbetween two sizes\n"
       L"size:5MB\t\tfrom 5 MB up to 6 MB\n"
       L"size:empty\tempty files\n"
       L"Units: B, KB, MB, GB, TB (base 1024). French aliases: taille:, vide, o/Ko/Mo/Go/To.\n"
       L"date:today\tmodified today (also yesterday, 7d, 2026, 2026-12, 2026-12-19)\n"
       L"date:>2026-01-31\tafter this day (also <, >=, <=, and ranges: 2026-01..2026-03)\n"
       L"ext: and size: only find files.\n"
       L"Example: report ext:pdf size:>1MB date:7d\n\n"
       L"REGEX MODE (\".*\" button or Ctrl+Shift+R)\n"
       L"Case-insensitive ECMAScript regular expressions, searched in the name:\n"
       L"^IMG_\\d{4}\\.jpe?g$\tIMG_0001.jpg, img_1234.jpeg…\n"
       L"\\.(mp4|mkv|avi)$\tvideos\n"
       L"^(?!.*\\.tmp$)\t\teverything except .tmp files\n"
       L"\\d{4}-\\d{2}-\\d{2}\ta YYYY-MM-DD date in the name\n\n"
       L"An invalid expression is reported in the status bar.",
       L"La zone de recherche filtre le dossier courant. Avec « Sous-dossiers », la recherche "
       L"parcourt toute l'arborescence en arrière-plan (50 000 résultats au plus).\n\n"
       L"MODE NORMAL\n"
       L"rapport\t\tnoms contenant « rapport »\n"
       L"*.pdf\t\tnoms se terminant par .pdf\n"
       L"photo??.jpg\t? = un caractère quelconque\n"
       L"*.jpg;*.png\tplusieurs motifs séparés par « ; »\n\n"
       L"TYPE D'ÉLÉMENT (préfixe, dans les deux modes)\n"
       L"fichier:rapport\tfichiers seulement (aussi « file: »)\n"
       L"dossier:photo*\tdossiers seulement (aussi « dir: »)\n"
       L"dossier:\t\ttous les dossiers\n\n"
       L"OPTIONS (n'importe où, combinables)\n"
       L"ext:pdf\t\textension (plusieurs : ext:jpg,png)\n"
       L"taille:>100Mo\tplus de 100 Mo (aussi <, >=, <=)\n"
       L"taille:1Mo-1Go\tentre deux tailles\n"
       L"taille:5Mo\tde 5 Mo à moins de 6 Mo\n"
       L"taille:vide\tfichiers vides\n"
       L"Unités : o, Ko, Mo, Go, To (base 1024). Aussi en anglais : size:, empty, B/KB/MB/GB/TB.\n"
       L"date:hier\tmodifié hier (aussi aujourd'hui, 7j, 2026, 2026-12, 2026-12-19)\n"
       L"date:>2026-01-31\taprès ce jour (aussi <, >=, <=, et plages : 2026-01..2026-03)\n"
       L"ext: et taille: ne trouvent que des fichiers.\n"
       L"Exemple : rapport ext:pdf taille:>1Mo date:7j\n\n"
       L"MODE REGEX (bouton « .* » ou Ctrl+Maj+R)\n"
       L"Expressions régulières ECMAScript, sans distinction de casse, cherchées dans le nom :\n"
       L"^IMG_\\d{4}\\.jpe?g$\tIMG_0001.jpg, img_1234.jpeg…\n"
       L"\\.(mp4|mkv|avi)$\tvidéos\n"
       L"^(?!.*\\.tmp$)\t\ttout sauf les .tmp\n"
       L"\\d{4}-\\d{2}-\\d{2}\tune date AAAA-MM-JJ dans le nom\n\n"
       L"Une expression invalide est signalée dans la barre d'état.")
NE_STR(HelpAboutTitle, L"About Native Explorer", L"À propos de Native Explorer")
NE_STR(HelpAboutFmt,
       L"Native Explorer — version %s\n\n"
       L"Native file manager for Windows (Win32, C++20).\n"
       L"Tabs, dual pane, preview, recursive search with regular expressions, "
       L"background file operations with undo (Ctrl+Z).\n\n"
       L"Copies, moves and deletions use the Windows copy engine "
       L"(IFileOperation): same conflict and progress dialogs as Explorer.\n\n"
       L"Archives: bit7z 4.1.0 (Mozilla Public License 2.0, github.com/rikyoz/bit7z) and the 7z.dll of the "
       L"installed 7-Zip. Licenses: THIRD-PARTY-NOTICES.md, in the .zip download and with the source code.",
       L"Native Explorer — version %s\n\n"
       L"Explorateur de fichiers natif pour Windows (Win32, C++20).\n"
       L"Onglets, double panneau, aperçu, recherche récursive avec expressions régulières, "
       L"opérations sur les fichiers en arrière-plan avec annulation (Ctrl+Z).\n\n"
       L"Les copies, déplacements et suppressions utilisent le moteur de copie de Windows "
       L"(IFileOperation) : mêmes dialogues de conflit et de progression que l'Explorateur.\n\n"
       L"Archives : bit7z 4.1.0 (Mozilla Public License 2.0, github.com/rikyoz/bit7z) et le fichier 7z.dll de "
       L"7-Zip installé. Licences : THIRD-PARTY-NOTICES.md, dans le téléchargement .zip et avec le code source.")
