# The patches have the names of the volumes in English and Polish. In other languages they
# are English until somebody translates them; without this they would be their identifiers.
python volume_texts() {
    import glob, os, re
    i18n = os.path.join(d.getVar('S'), 'i18n')
    with open(os.path.join(i18n, '%s.en_GB.ts' % d.getVar('BPN')), encoding='utf-8') as f:
        messages = re.findall(r' *<message id="id-volume-[a-z]+">.*?</message>\n', f.read(), re.S)
    for ts in glob.glob(os.path.join(i18n, '*.ts')):
        with open(ts, encoding='utf-8') as f:
            text = f.read()
        new = ''.join(m for m in messages if re.search('"id-volume-[a-z]+"', m).group(0) not in text)
        if new:
            with open(ts, 'w', encoding='utf-8') as f:
                f.write(text.replace('</context>', new + '</context>', 1))
}
do_patch[postfuncs] += "volume_texts"
