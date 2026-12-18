"""Eye-crop labelling pipeline for the drowsiness detection project.

Builds an OCEC (open/closed eye) dataset that reproduces the *deployment*
domain: VGA frame -> JPEG round-trip -> eye crop -> 32x32 grayscale patch.

Everything here is offline. No model is trained in this package; it only
produces the dataset + manifest consumed by the training step.
"""

__all__ = ["config", "geometry", "degrade", "face_teacher"]
