#!/usr/bin/env bash
# deliver.sh TO FILE...: hands letters to the test server, as another server would
to=$1; shift
for f in "$@"; do
  curl -sS --url "smtp://${SMTP:-127.0.0.1:25}/mail.example.net" --mail-from someone@example.net --mail-rcpt "$to" -T "$f" || exit 1
done
