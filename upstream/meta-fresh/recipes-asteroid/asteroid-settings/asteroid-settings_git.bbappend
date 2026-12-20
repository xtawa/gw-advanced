FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI:append:fresh = " file://0001-Separate-volumes.patch file://0002-SSH.patch"

# Later than those of the other layers that patch it
PR:append:fresh = ".volumes1.ssh1"

inherit volume-texts

# As the volumes: English where nobody has translated them yet
python ssh_texts() {
    import glob, os, re
    i18n = os.path.join(d.getVar('S'), 'i18n')
    with open(os.path.join(i18n, '%s.en_GB.ts' % d.getVar('BPN')), encoding='utf-8') as f:
        messages = re.findall(r' *<message id="id-ssh-(?!mode")[a-z-]+">.*?</message>\n', f.read(), re.S)
    for ts in glob.glob(os.path.join(i18n, '*.ts')):
        with open(ts, encoding='utf-8') as f:
            text = f.read()
        new = ''.join(m for m in messages if re.search('"id-ssh-[a-z-]+"', m).group(0) not in text)
        if new:
            with open(ts, 'w', encoding='utf-8') as f:
                f.write(text.replace('</context>', new + '</context>', 1))
}
do_patch[postfuncs] += "ssh_texts"
