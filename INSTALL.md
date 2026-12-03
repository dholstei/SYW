
# Install Git and optionally share SYW revisions with a reviewer

SYW records revisions in a local Git repository on the writer's computer. To share
them, the writer pushes that repository to an institution's server. The reviewer clones it
once, then pulls new revisions as they arrive. Writers can keep recording revisions
offline and push when they reconnect.

The example uses an Ubuntu server running OpenSSH and Gitolite. Writer `alex` can
push to `writing/alex-proposal`. Reviewer `ms-lee` can read its entire history.
Replace `git.institution.example` with a hostname reachable from the client machines.

# Required, minimum SYW dependency

## Install Git on each client

SYW itself does not run `git`: it reads and writes the repository with the libgit2 library built into it.
The Git command line is still needed for the one-time setup below (user name and e-mail, keys, remotes) and is
the tool of choice for anything SYW does not do (merging, pulling).

| Client | Installation |
| --- | --- |
| Windows 11 x64 | In PowerShell, run `winget install --source winget --exact --id Git.Git`. Open **Git Bash** for the remaining client commands. |
| Debian or Ubuntu | Run `sudo apt update && sudo apt install git openssh-client`. This also applies inside a Chromebook's Linux development environment when the institution enables it. |
| Fedora or CentOS Stream | Run `sudo dnf install git openssh-clients`. |

In each person's own OS account, verify the installation and set the name and email
that should appear on their commits. On a shared OS login, run the two configuration
commands inside each person's repository and omit `--global`.

```sh
git --version
ssh -V
git config --global user.name "Alex Rivera"
git config --global user.email "alex@institution.example"
```

**NOTE:** The repo may be shared as ZIP files without a need for live sharing, the writer may ZIP up and share the containing git repo where the whole document history is stored.  Live sharing can be implemented for any existing git repo without loss of data or history.

# Shared SYW, *Optional*

## Create a personal SSH key on each client (sharing through existing Git server, eg: [GitHub](https://github.com/))

The administrator, writer, and reviewer each run these commands on their own machine.
Use a distinct key filename for the institution. If this file already exists and is the
intended institution key, reuse its public half. Enter a passphrase when creating a key.

```sh
mkdir -p ~/.ssh
ssh-keygen -t ed25519 -f ~/.ssh/id_ed25519_syw -C "alex@institution.example"
cat ~/.ssh/id_ed25519_syw.pub
```

Send the **single line from the `.pub` file** to the institution Git administrator.
The file without `.pub` is the private key and stays on the machine that created it.
In `~/.ssh/config`, add this entry so Git selects the institution key for this server.

```sshconfig
Host git.institution.example
    User git
    IdentityFile ~/.ssh/id_ed25519_syw
    IdentitiesOnly yes
```

SYW signs in through the SSH agent: libgit2 does not read `~/.ssh/config`, so `IdentityFile` above is
for the Git command line only, and a key with a passphrase works in SYW only once the agent holds it
(without an agent SYW also tries `~/.ssh/id_ed25519`, `id_ecdsa` and `id_rsa` if they have no passphrase).
Unlock the key before starting SYW. If the desktop already provides an SSH agent, run just the second
command. Otherwise use both commands and start SYW from that same terminal or Git Bash session so it
inherits the agent.

```sh
eval "$(ssh-agent -s)"
ssh-add ~/.ssh/id_ed25519_syw
```

## Set up Git server (sharing through new, institutional Git server)

On a fresh Ubuntu server, the administrator installs Git, OpenSSH, and Gitolite.
Leave the Gitolite package's administrator-key prompt empty for the explicit setup
below. Allow the institution clients to reach the server on TCP port 22 over the institution
network or VPN.

```sh
sudo apt update
sudo apt install git openssh-server gitolite3
sudo ssh-keygen -A
sudo systemctl enable --now ssh
ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub -E sha256
```

**This is the server's SSH host key.** OpenSSH normally creates it at installation.
`ssh-keygen -A` generates any missing default host keys. To display the public key
itself, run `cat /etc/ssh/ssh_host_ed25519_key.pub`. Give clients the SHA256
fingerprint through a trusted institution channel. They should match it to the ED25519
fingerprint shown on their first SSH connection before accepting it.

Copy the administrator's **client public key** to the server as `admin.pub` in the
current directory. Create a dedicated service account and initialize Gitolite with
that key. Gitolite uses the basename `admin` as the administrator's identity.

```sh
sudo useradd --system --user-group --create-home --home-dir /home/git --shell /bin/bash git
sudo install -o git -g git -m 0644 admin.pub /home/git/admin.pub
sudo -iu git gitolite setup -pk /home/git/admin.pub
```

## Grant the writer and reviewer access

Back on the **administrator's client**, verify the host fingerprint on first contact.
Gitolite should greet the administrator as `admin`.

```sh
ssh -T git@git.institution.example info
git clone git@git.institution.example:gitolite-admin.git
cd gitolite-admin
```

Save Alex's public key as `keydir/alex.pub` and the reviewer's as `keydir/ms-lee.pub`.
Append this stanza to `conf/gitolite.conf`, keeping the existing administrator entry.

```text
repo writing/alex-proposal
    RW = alex
    R  = ms-lee
```

```sh
git add conf/gitolite.conf keydir/alex.pub keydir/ms-lee.pub
git commit -m "Give Alex a writing repository and Ms. Lee review access"
git push
```

That push creates the bare repository and applies its permissions. For another
writer, add their public key and a separate repository stanza. Each reviewer can
clone the repositories that list their Gitolite identity.

## Push from SYW and review as the reviewer

**On the writer's client**, start in the writing folder. For a new folder, run
`git init -b main`. For an existing SYW project, keep its history and check
`git remote -v`. If it has no remote, connect the institution repository once:

```sh
git remote add origin git@git.institution.example:writing/alex-proposal.git
git ls-remote origin
```

A successful `ls-remote` can print nothing while the server repository is empty.
If `origin` already points to the institution repository, use it as configured. If
the project already pushes elsewhere and you want future SYW pushes for this branch
to go to institution, keep the existing remote and add the institution under a separate name.
After the branch has a commit, set its upstream once:

```sh
git remote add institution git@git.institution.example:writing/alex-proposal.git
git push -u institution HEAD
```

Open the document in SYW and save a revision with a comment. **File → Push** sends
the current branch and sets its upstream on the first push. With **Auto push**
enabled, saving a revision also pushes it. SYW uses the configured remote directly.
Run `git branch -vv` to see which remote branch it tracks.

**On the reviewer's client**, clone after the writer's first push. Use the writer's
actual branch name if it differs from `main`.

```sh
git clone --branch main git@git.institution.example:writing/alex-proposal.git alex-review
cd alex-review
git log -1 --format=%B
```

For the next review, run `git pull --ff-only` in `alex-review`. To see how the
latest revision changed a document, run `git log -p -1 -- Proposal.md`, substituting
the document's filename. The reviewer can review the exported Markdown and comments
without an account in the writer's online editor.

## If the institution uses HTTPS (SSL/TLS)

The SSH server above is ready to use after step 5. A institution that also hosts an
**HTTPS Git endpoint** needs a TLS certificate for its DNS name. The HTTPS service
presents this certificate to clients. The Git service handles user authentication
and repository permissions separately.

For an institution-issued certificate, run the following with OpenSSL 3 in a new, private
directory on the HTTPS server. Substitute the real hostname in both places.

```sh
umask 077
openssl req -new -newkey rsa:3072 -noenc \
    -keyout git-server.key -out git-server.csr \
    -subj "/CN=git.institution.example" -addext "subjectAltName=DNS:git.institution.example"
openssl req -in git-server.csr -noout -pubkey > git-server-public.pem
```

`git-server-public.pem` is the requested TLS public key. Send `git-server.csr` to
the institution's certificate authority for signing. Keep `git-server.key` on the server.
Install the issued certificate and its chain alongside the matching private key in
the HTTPS service or reverse proxy. For a private CA, institution IT distributes the CA
root to the clients' Git trust store. Use the HTTPS clone URL supplied by that service.

## References

- [Git for Windows installation](https://git-scm.com/install/windows)
- [Ubuntu OpenSSH server setup](https://ubuntu.com/server/docs/how-to/security/openssh-server/)
- [Ubuntu Gitolite setup and repository permissions](https://ubuntu.com/server/docs/how-to/backups/install-gitolite/)
- [OpenSSL certificate request and public key options](https://docs.openssl.org/3.5/man1/openssl-req/)
