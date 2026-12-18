"""Adaptive safety layer: calibration, drift and hard-example selection.

Nothing in this package changes the alarm policy. It only answers three
questions the fixed policy cannot answer by itself:

  * what does this driver's P(closed) distribution look like (calibration),
  * is the current input still inside the distribution the model was
    calibrated on (drift), and
  * which frames are worth sending back for a human label (hard examples).

The firmware mirror lives in firmware/main/calibration.* and drift.*; the
numbers below are the evidence that those modules are worth porting.
"""
