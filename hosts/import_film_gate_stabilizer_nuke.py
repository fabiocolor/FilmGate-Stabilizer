"""Run in Nuke's Script Editor; imports a native editable FilmGate Stabilizer node."""
import nuke


def import_film_gate_stabilizer():
    path = nuke.getFilename('Import FilmGateStabilizer.nk', '*.nk')
    if not path:
        return
    with nuke.Undo():
        nuke.nodePaste(path)
    nuke.message('FilmGate Stabilizer imported. Match source dimensions and frame numbers; review bypassed frames in review.txt.')


if __name__ == '__main__':
    import_film_gate_stabilizer()
