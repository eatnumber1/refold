# How fast refold has to be, and why

refold may be slow, but every file must stay usable straight from the store. A
form that breaks a limit below is not used, however much it saves. Among the
forms that keep the limits, the smallest wins. So a trade between size and speed
needs no question to the owner.

The owner agreed to this on 2026-12-28. The limits are goals: what breaks them
today is at the end. They hold for normal mode. [The
design](/DESIGN.md#60-constant-cost) says besides that a read may not get slower
with the size of the object, and how refold calculates the slowest read of a
file before it stores it. A layer that would take longer than the limits for
starting and jumping is stored in a faster way. The limits for starting and
jumping can be changed for a store, with `refold limits`.

"One core" on this page is a whole core with both of its threads. So half of the
reference machine is two cores.

## The limits

They hold on the reference machine, a home server from 2012: a Xeon E3-1290 V2
(4 cores, no AVX2), 31 GiB of memory and hard disks. Most machines are faster.

| What is done | Limit | Based on |
|---|---|---|
| Start a film or sound, or jump in it | 5 s | The owner's choice; viewers of web video begin to leave after 2 s |
| Open anything else, or jump in it, archives in archives included | 10 s | Attention is lost after 10 s |
| Play a film | At its average bitrate with half of the processor, and at that of its busiest 30 s with all of it | Peaks of about twice the average, and other programs on the machine |
| Open a photo | 10 s for a JPEG of 11 MB or a raw photo of 64 MB | Attention, and sizes of photos |
| Copy any other file | None, the speed is reported | No data gives a number |
| List folders, see sizes and dates | Nothing is unpacked | Arithmetic below |
| Memory | 1 GiB for each file being read | The largest dictionary found, and the memory of the machine |
| Save a new file | Taken in at 118 MB/s, shrunk afterwards | A gigabit line |
| Work in the background on new files, all together | On average 1 s of one core for each MB: packing, checking and making an index | What heavy users download in a month |
| That work in any one format | 10 s of one core for each MB (proposed) | Below |
| That work on any one file | One day with half of the processor (proposed) | Below |
| Convert files that are there already | None | The owner's choice: new files come first |

## Starting and jumping

- **Films:** a study of online video found that viewers begin to leave when a
  start takes more than 2 s, and 5.8% more leave with each further second
  ([University of
  Massachusetts](https://www.sciencedaily.com/releases/2012/11/121113134805.htm)).
  Those were strangers on the web. The owner of a film waits longer.
- **Everything else:** after 1 s people notice the wait, and after 10 s they
  turn to something else ([Nielsen Norman
  Group](https://www.nngroup.com/articles/website-response-times/)).
- **Disks wait too:** a sleeping hard disk needs 20 s, and up to 30 s, before it
  answers ([a manual of
  Seagate](https://www.seagate.com/www-content/product-content/ironwolf/en-us/docs/100818527d.pdf)).
- **Programs don't give up sooner:** Windows waits 60 s for a file server
  ([Microsoft](https://learn.microsoft.com/en-us/archive/blogs/openspecification/smb-2-x-and-smb-3-0-timeouts-in-windows)).

## Playing films

If half of the processor is enough for the average, all of it can unpack twice
as fast as the film plays. Two things need that room:

- **Busy scenes:** Apple tells makers of streams to keep the peak at no more
  than 200% of the average bitrate ([quoted
  here](https://streaminglearningcenter.com/blogs/encoding-hls-delivery-understanding-bitrate-rules.html)).
  Google's Android player plans with 70% of the speed that it measures
  ([source](https://github.com/androidx/media/blob/release/libraries/exoplayer/src/main/java/androidx/media3/exoplayer/trackselection/AdaptiveTrackSelection.java)).
- **How busy they get:** in 20 films, H.264 and H.265, the busiest 30 s had 1.6
  times the average bitrate in the median, and 2.4 times at the most. The
  busiest 10 s had up to 3.7 times, which a few seconds unpacked ahead even out.
  Films with a high average have flatter peaks, since the disc allows no more.
- **Other programs:** a media server on the same machine converts video.

So each film is checked twice before a form is chosen for it: its average with
half of the processor, and its busiest 30 s with all of it.

How much time that leaves depends on the bitrate:

- **H.264, 40 Mbit/s: 0.4 s of one core for each MB.** That is the most a
  [Blu-ray
  disc](https://en.wikipedia.org/wiki/Comparison_of_high_definition_optical_disc_formats)
  allows for video.
- **H.265, 80 Mbit/s: 0.2 s of one core for each MB.** A film of two hours that
  fills an [Ultra HD Blu-ray](https://en.wikipedia.org/wiki/Ultra_HD_Blu-ray) of
  66 GB has 73 Mbit/s on average, its sound included. A film that fills one of
  100 GB has more, and may not play.

A film stays as it is until a form can play it. The largest are no exception.

## Photos and other whole files

A photo is only useful once all of it is read, so the 10 s hold for the whole
file. Programs that make thumbnails read whole photos too. On all four cores the
limit asks for 1.1 MB/s for JPEG and 6.4 MB/s for raw photos.

In a large private collection nearly all JPEGs and most raw photos are smaller
than these. For comparison, a camera of 61 megapixels writes [64 to 73
MB](https://www.alphashooters.com/sony-a7rv-file-size) as compressed raw.

For other files, such as disc images, no data was found that gives a number.
Their first bytes come within 10 s, and refold reports how long the rest takes.

If each file had to be unpacked for even 1 s to show its size, a folder of 1,000
files would take 17 minutes. So sizes and dates come from the index alone.

## Memory

A packed archive needs its whole dictionary in memory. The largest one met so
far needs 305 MiB. Two parts unpacked at once need twice that, and refold keeps
another 128 MiB of unpacked data. Four files read at once then take 13% of the
reference machine's memory. The zstd program, for comparison, refuses to use
more than 128 MiB for this unless told otherwise
([source](https://github.com/facebook/zstd/blob/dev/lib/zstd.h)).

## New files

A download into a slow store would crawl, and could stop the program that writes
it. So new data is kept as it comes, and shrunk in the background.

- **It can freeze a client:** Transmission 4.1.5 writes and reads files in the
  one thread that also serves all its peers
  ([source](https://github.com/transmission/transmission/blob/4.1.5/libtransmission/peer-msgs.cc)).
  While a write takes seconds, every download and upload stands still. A block
  that did not come within 25 s is asked for again.
- **Others wait:** libtorrent, the library in qBittorrent, stops reading from
  its peers when too much data waits for the disk, [until the disk catches
  up](https://github.com/arvidn/libtorrent/blob/RC_2_0/include/libtorrent/settings_pack.hpp).
  Both are read from their source and not tried.
- **It would crawl:** shrinking H.264 while it arrives took 5 to 9 s of one
  core for each MB with the first form. With four cores that is 0.4 to 0.8
  MB/s, so a film of 50 GB would take 17 to 31 hours. A form that keeps the
  limit would still do only 4 MB/s, while the average cable line in the US is
  sold with 609 Mbit/s, or 76 MB/s ([OpenVault, second quarter of
  2026](https://openvault.com/wp-content/uploads/2026/07/2Q26-Final-OVBI.pptx.pdf)).
- **Taking in, 118 MB/s:** a gigabit line carries no more. A hard disk can write
  that fast if the data is written as it is, with little more than a checksum.
- **Shrinking, 1 s for each MB:** it only has to keep up over weeks. 5.9% of US
  cable homes use more than 2 TB a month and 0.2% more than 5 TB (the same
  report). Shrinking 5 TB a month with half of the reference machine leaves 1 s
  of one core for each MB, packing and checking together. For 2 TB it is 2.6 s.

Until a file is shrunk it takes its full space, and reads like any other file.

Work in the background may also make reading faster, for example by an index of
places in a solid archive where reading can start. It counts as shrinking does,
and two more limits are proposed, which the owner has not confirmed:

- **10 s for each MB in any one format:** the average leaves room for a slow
  format only while little of it arrives. Ten times the average lets it be a
  tenth of the new data, if the rest costs next to nothing.
- **One day for any one file, with half of the processor:** this decides about
  algorithms that take very long to make an index. At 10 s for each MB, a day is
  enough for 17 GB. A larger file needs a cheaper form.

**What gives way:** the limits hold one at a time, and not all together on a
busy machine. Shrinking takes only the time that nothing else wants, and stops
while a film plays. A day with an unusual amount of new data is worked off over
the next days.

Questions that are open for the design of the file system:

- **Order of writing:** torrent clients write in random order, some through
  `mmap`, so a file can only be shrunk once it is complete.
- **Seeding:** a file that is still being seeded is read in small pieces all
  over. Once it is shrunk, a piece at a new place takes up to 5 s, and a client
  like Transmission does nothing else meanwhile. Such files may have to stay as
  they are until seeding ends. Clients that leave the disk to threads of its own
  suffer less: libtorrent 2.1 has 10 of them
  ([source](https://github.com/arvidn/libtorrent/blob/RC_2_1/src/settings_pack.cpp)).

## What breaks the limits today

"Cloud" is a rented machine that is faster than the reference machine, and
"reference" is that machine while other work kept it very busy.

| Form | Today | Limit | Factor missing |
|---|---|---|---|
| H.264, shrinking | 0.9 to 1.2 s for each MB (cloud) | 1 s | up to 1.2 |
| H.265, playing | 6.6 s for each MB (reference) | 0.2 s | about 33 |
| WAVE, shrinking | 7 s for each MB (cloud) | 1 s, and 10 s at most | 7 |
| .tar.gz and PDF, shrinking | 2.5 to 5 s for each MB (cloud) | 1 s, and 10 s at most | 2.5 to 5 |
| PNG, shrinking | 8 s for each MB, and 14 s for small ones (cloud) | 1 s, and 10 s at most | 8 to 14 |
| H.265, a jump | 7.8 s, 9.0 s at worst (reference) | 5 s | 1.6 to 1.8 |
| PPMd in a 7z that hardly shrinks | 12 s (cloud) | 10 s | 1.2 |

Not measured on the reference machine yet: H.264, and raw photos as whole files.

The PNGs are 99 public ones of 33 MB together, and all but two are smaller than
600 KB. Pictures of flat colours take the longest, 53 s for each MB and up to 92
s, since they unpack to 20 to 70 times their size. Undoing their Deflate is most
of that. Without them the small ones take 9 s.

H.264 has a form that is much simpler, and not just better written, since
2026-12-28 ([DESIGN.md](/DESIGN.md), 6.5). It saves 3% to 5%, and the one
before saved 5% to 6%. Reading takes 0.35 to 0.48 s of one core for each MB
(cloud), the most at 4 Mbit/s, where a film needs a tenth of what one of 40
Mbit/s does. A video in a RAR 4 is read at a new place in 0.4 to 1.1 s, and a
WAVE file in one in 1.5 to 3.7 s. H.265 has to follow. What shrinking takes is
the sum of what was measured apart: trying whether a slice comes back, storing
it and reading it once more.
