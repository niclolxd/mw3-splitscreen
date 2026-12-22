#!/usr/bin/perl
# callsites.pl EXE VA [VA...]: list direct call (E8) and jmp (E9) sites in a PE x64 exe whose rel32 target is VA.
# Prints "site_va  kind  bytes" so hooks can patch call sites (the game exe is not modified).
use strict; use warnings;
my ($exe, @want) = @ARGV;
die "usage: callsites.pl EXE VA...\n" unless $exe && @want;
open my $fh, '<:raw', $exe or die "$exe: $!";
local $/; my $d = <$fh>; close $fh;
my $pe = unpack('V', substr($d, 0x3c, 4));
my $nsec = unpack('v', substr($d, $pe + 6, 2));
my $optsz = unpack('v', substr($d, $pe + 20, 2));
my $base = unpack('Q<', substr($d, $pe + 24 + 24, 8));
my $sh = $pe + 24 + $optsz;
my %want = map { (hex($_) => $_) } @want;
for my $i (0 .. $nsec - 1) {
  my $s = $sh + $i * 40;
  my ($name, $vsz, $va, $rsz, $raw, undef, undef, undef, undef, $ch) = unpack('a8 V V V V V V v v V', substr($d, $s, 40));
  next unless $ch & 0x20000000;  # executable sections only
  my $end = $raw + ($rsz < $vsz ? $rsz : $vsz);
  for (my $o = $raw; $o + 5 <= $end; $o++) {
    my $op = ord(substr($d, $o, 1));
    next unless $op == 0xE8 || $op == 0xE9;
    my $rel = unpack('l<', substr($d, $o + 1, 4));
    my $site = $base + $va + ($o - $raw);
    my $tgt = $site + 5 + $rel;
    next unless exists $want{$tgt};
    printf "0x%x  %s -> 0x%x  %s\n", $site, $op == 0xE8 ? 'call' : 'jmp ', $tgt, unpack('H*', substr($d, $o, 5));
  }
}
