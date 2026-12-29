<!-- Portions Copyright 2026 The Hollycast Authors -->
# Convert disc images to CHD

**Dev · Standalone** · Got a folder full of GDI files and tracks? You can turn each game into one CHD and keep the originals. Master 1.4.7 can play CHDs. You need Dev to make them in HollyCast.

## Try one game first

1. Extract ZIP or 7z archives. Keep the files for each disc together. Open **Settings → CHD Convert** or **Tools → CHD Convert** from the desktop menu.
2. Choose the **ROM input** and select **Browse source**. For a GDI or CUE/BIN game, pick the GDI or CUE file. If the picker asks for a folder, choose the one containing that descriptor and its tracks. For CDI or ISO, pick the image itself.
3. For a standalone ISO, choose data CD for a single-track data CD or leave it set for DVD. Use a CUE sheet for a mixed-mode CD. Only supported DiscJuggler CDI layouts can be converted.
4. Use **Browse output** to pick a writable folder with enough free space. Run **Preconvert check**. Check the results for missing tracks, name conflicts, unsupported layouts or existing files.
5. Start with **Balanced** and leave **Verify CHD before saving** on. Select **Run conversion now**. With verification enabled, HollyCast checks the result before saving it. Existing outputs are skipped.
6. Open the CHD and make sure the game loads. To keep it in your library, add its folder under **Settings → General → Content Paths** and choose **Rescan Content**. If you scan both folders, you may see both copies.

## Convert a folder

Choose **Folder of mixed roms** to include subfolders. Run the check before starting a large batch. **Convert two games at once** lets two games share the available processing time. Leave it off if you want to run one at a time.

**Fast** prioritizes time. **High** and **Archive** spend longer trying to save space. To see if the difference is worth it, try **Benchmark all profiles** on one game. It writes a separate CHD for each profile, so allow extra space.

**Cancel conversion** keeps finished games and discards unfinished output. If a game failed, fix the missing files or free up space, then choose **Retry failed conversions**. If the check reports a missing track, make sure the names in the GDI or CUE still match what’s in the folder.
