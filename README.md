# PPG Acquisition and Arrhythmia Screening

Arduino UNO + MAX30102 + 16×2 I2C LCD photoplethysmography (PPG) acquisition prototype with a self-contained Jupyter notebook for FFT analysis, 4th-order Butterworth bandpass filtering (`scipy`), systolic peak and ectopic-beat detection, comparison against `NeuroKit2`, and an IEEE progress report.

## Project Structure

```text
ppg-arrhythmia/
├── firmware/
│   └── max30102_ppg_logger/
│       └── max30102_ppg_logger.ino   # Arduino UNO + MAX30102 (100 Hz) + 16x2 I2C LCD
├── notebooks/
│   └── ppg_arrhythmia.ipynb          # 6-step analysis notebook (exports PNG plots)
├── scripts/
│   └── record_serial.py              # Records Arduino USB serial output to data/raw/*.csv
├── data/
│   ├── raw/                          # Live Arduino recordings
│   └── sample/
│       ├── bidmc_01_Signals.csv      # Real clinical PhysioNet BIDMC PPG (125 Hz)
│       └── bidmc_01_Numerics.csv     # Bedside monitor HR and SpO2 reference
├── report/
│   ├── report.tex                    # IEEE LaTeX progress report
│   ├── references.bib                # BibTeX citations
│   ├── report.pdf                    # Compiled PDF report
│   └── figures/                      # PNG figures exported by the notebook
└── requirements.txt
```

## Quick Start

1. **Upload Arduino Sketch:** Open `firmware/max30102_ppg_logger/max30102_ppg_logger.ino` in Arduino IDE, install **SparkFun MAX3010x Pulse and Proximity Sensor Library** and **LiquidCrystal I2C** (Frank de Brabander), upload, and close Serial Monitor.
2. **Record Live Data:**
   ```powershell
   .\.venv\Scripts\Activate.ps1
   python scripts/record_serial.py --trial resting --duration 60
   ```
3. **Run Analysis:** Open `notebooks/ppg_arrhythmia.ipynb` in PyCharm or JupyterLab and run all cells. Once `data/raw/resting.csv` exists, the notebook automatically switches from the PhysioNet sample to your live Arduino recording and updates `report/figures/*.png`.
