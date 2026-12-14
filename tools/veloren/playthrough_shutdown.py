"""Run Veloren playthrough verification, then wait 10 minutes before shutdown."""

import sys

from v09_shutdown import main as shutdown_cli


TASK = "VELOREN_PLAYTHROUGH"
GRACE_SECONDS = 10 * 60


if __name__ == "__main__":
    try:
        sys.exit(shutdown_cli(task=TASK, grace=GRACE_SECONDS, adjustable_grace=False, description=__doc__))
    except (ValueError, OSError) as error:
        sys.exit(str(error))
