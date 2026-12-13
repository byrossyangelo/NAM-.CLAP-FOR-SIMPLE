# Getting NeuralAmpModeler.clap (no coding needed)

1. Make a free account at github.com and click **New repository** (any name, set it to Private). 
2. Unzip this package on your computer. On the new repo's page click
   **uploading an existing file**, drag in EVERYTHING from inside the unzipped
   `mpc-simple-plugin-sdk-main` folder (including the hidden `.github` folder -
   if your file manager hides it, turn on "show hidden files"), and click **Commit changes**.
3. Click the **Actions** tab. A run called "Build NeuralAmpModeler.clap for MPC"
   starts by itself (a few minutes). Wait for the green tick.
   (If it's red, click it and send me the error text.)
4. Click the finished run, scroll to **Artifacts**, download **NeuralAmpModeler-clap**, unzip it.
5. On the MPC's SD card: put `NeuralAmpModeler.clap` in `MPC-Simple/Plugins/`,
   and make a folder `MPC-Simple/Plugins/nam_models/` containing your `.nam` files.
6. Restart MPC Simple. Look for "Neural Amp Modeler" in the effects list.
   If the SD card has no `nam_models` folder or it's empty, the page says "No models".
