# Data protection, consent, and ethics

This is a course project, not a deployed product. The points below are what the
prototype actually does, what it would need before a real installation, and
which failure modes carry ethical weight. They are written to be checkable
against the code, not to claim compliance with any regime.

## 1. Who is in the data

| data | who | where it lives | leaves the machine? |
|---|---|---|---|
| 4 phone clips (2 bare-faced, 2 with glasses) | the author, alone | `data/raw/self/` (git-ignored) | no |
| 3,433 + 3,410 eye patches | the author | `data/crops/`, manifests (git-ignored) | no |
| MRL Eye (84,898 IR crops) | 37 public-dataset subjects | `data/raw/mrlEyes_2018_01.zip` | no |
| derived metrics, CSVs, contact sheets | the author | `data/raw/self/`, `docs/` | no |
| device telemetry and events | scalar values only | server database | local network only |

No clip contains a second person. If one ever did, it would not be added: the
only defensible use of this data is the author measuring his own face, and one
subject cannot support a generalisation claim anyway
([`datasets.md`](datasets.md)).

## 2. Consent

The self-recorded clips are of the author, recorded by the author, for this
project. There is no third-party consent to obtain because there is no third
party.

The MRL Eye Dataset is used under its research-use terms. It is not
redistributed, and no MRL image is committed: the raw archive is downloaded by
the importer, the derived crops and manifests are git-ignored, and the manifests
are file lists rather than images. Model weights are derived from MRL; they stay
inside this academic project, and publishing them as a product would need the
licence checked again, not assumed.

## 3. What is stored, and what is not

The device keeps **no images**. Frames exist in PSRAM for the duration of one
loop iteration and are freed (`cam::free_img`). What the server receives is
numbers and short JSON objects: probabilities, PERCLOS, IOD, MAR, a pitch angle,
counters, and state names. There is no face template, no embedding, and no
identity column. `dev` is derived from the last three MAC bytes of the board,
not from a person.

That makes the records **pseudonymous, not anonymous**. A session row can be
joined to a vehicle and a shift; "which board" is often enough to answer "which
driver". The privacy argument is therefore about *minimisation and retention*,
not about being unable to identify anyone.

Retention is explicit rather than accidental: `Store.prune()` deletes telemetry
older than a caller-chosen cutoff, and the reporting copy is a 5 s projection
that contains no raw payloads. The device has no SD ring buffer yet; when it
does, it will hold events and scalars, not video, unless a separate decision is
made and documented.

The desktop test window is that separate, **opt-in** decision for the bench: a
test operator explicitly starts a run, and Bản 2 writes JPEG frames and an MJPEG
AVI only under `output/test-*/` on the PC. The Camera tab, the database and the
normal log still hold no images. A run should only be recorded with the seated
person's knowledge, and the output folder should be deleted when its evidence is
no longer needed.

## 4. Network posture

Nothing on the device uses TLS. That is a **scope decision, not a security
claim**: the link is assumed to be a vehicle/local network, the server is on the
same network, and an ESP32-S3 with a ~60 KB heap margin should not be doing a
handshake at boot. The server API has no authentication either.

Consequences that must be stated in a report:

* the HTTP page and `/api/ack` are reachable by anyone on the same LAN, and
  `/api/ack` can silence the buzzer for 10 s;
* telemetry and events are readable by anyone who can reach the broker or the
  TCP port;
* an installation on an untrusted network would need TLS, authentication, and a
  network boundary before it could be called safe. None of that is implemented.

The alarm itself never depends on the network, so a network attacker can hide
the data but cannot silence the local alert through MQTT, UDP or TCP. The local
HTTP ack is the one exception: `POST /api/ack` is reachable from the LAN, and
because each call re-arms a 10 s silence window, *repeated* calls can keep the
buzzer quiet. The physical button is the same mechanism without the network. A
deployment that treats the alarm as safety equipment would have to remove the
HTTP ack or gate it behind authentication.

## 5. Failure modes with ethical weight

| failure | who is harmed | what the design does |
|---|---|---|
| false positive (alarm while awake) | the driver: startle, distraction, learned ignoring of the alarm | hold 1.5 s / release 3 s, ack window, and `UNRELIABLE` instead of guessing when the eyes are hidden |
| false negative (drowsy but no alarm) | the driver and everyone around the vehicle | the safety target; microsleep is direct evidence (1 s) and does not wait for the 60 s PERCLOS trend |
| occlusion / glasses / low light | the driver, via a wrong decision either way | the observability FSM freezes PERCLOS and reports `EYES_HIDDEN` / `FACE_LOST` / `TOO_SMALL`; unobserved time is never credited as open or closed |
| one subject, one camera, one car | anyone generalising from the report | self data is calibration only; the best person-independent estimate is the all-37 MRL grouped CV (0.946 pooled, 0.927 mean, 0.728 worst), not a single 4-subject split; limitations are in `README.md` and `results.md` §8.6 |
| surveillance drift | a driver who did not agree to be measured | no images leave the device, no identity, retention is a policy call, and the report says the current build has no consent mechanism for a third party |

The false-positive row is not cosmetic. A detector that shouts at every blink is
worse than one that admits it cannot see, because the driver stops responding to
it. That is why the two state machines are separate, and why an unobservable eye
produces `UNRELIABLE` rather than `DROWSY`.

## 6. Before a real installation

The prototype would need all of the following, none of which is in the tree:

1. **Notice and consent** for the driver, including what is measured, how long
   it is kept, and who can read it.
2. **Access control** on the server API, the broker and the TCP port; the
   current build assumes a trusted LAN.
3. **Transport security** if any link leaves the vehicle, and a decision about
   where the certificate lives.
4. **A retention schedule** wired to `Store.prune()`, plus a deletion path for a
   driver who leaves.
5. **A DPIA-equivalent assessment** if records can be linked to an individual.
   In Vietnam, personal-data processing is governed by Decree 13/2023/ND-CP and
   its successors; other jurisdictions have equivalents. This document is not a
   legal opinion and does not certify compliance.
6. **A second camera and a second subject** before claiming the detector works
   for anyone other than the author.

## 7. Dual use and scope

The system detects drowsiness, not identity, emotion, or intent. It does not
record audio, does no face identification, and has no cloud path. The IR upgrade
that is kept cheap (same input channel, no input-path retrain) would make the
system work in darkness; that is a capability change with privacy consequences —
covert night-time sensing — and would need its own decision, not just a sensor
swap.

The honest scope statement for the report is the one in `README.md`: a working
offline pipeline, measured on one face and public IR data, with hardware
behaviour still unmeasured. Anything stronger is not supported by the evidence.
