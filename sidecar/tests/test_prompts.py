"""Spec tests for the reading rules in READER_PROMPT (M18.2).

Each rule must be stated in one sentence, found by the words it cannot do
without. The rest of the wording is free. Whether Claude follows the rules is a
live check: `scripts/usage_check.py PROJECT --check all`.

The citation rule is compared word for word, because it must not change. More
rules may follow it.

The prompt is sent with every request, so it has a length limit. It was 837
characters before M18.2.

M15.1 adds the image. That an image can be enough, so that the page is not read
too, is the tester's proposal: without it the rule "read only the current page
first" asks for a page that is already in the message. The limit stays.
"""

import re

import pytest

from reader_sidecar.prompts import READER_PROMPT

MAX_CHARS = 1500  # about 375 tokens
CITATION_RULE = (
    'When you state something taken from a PDF, cite its page as "p. N", for example "(p. 12)". '
    "N is the 1-based page number in the PDF file, not a number printed on the page."
)
TEXT = " ".join(READER_PROMPT.split())
# A sentence ends before a capital letter, so "p. 12" does not end one.
SENTENCES = re.split(r"(?<=[.!?:])\s+(?=[A-Z])", TEXT)

IN_CHAT = r"\b(chat|conversation|context)\b"
RULES = {
    "answer from pages already read": [r"\balready\b|\bearlier\b|\bbefore\b", r"\bread\b", r"\bpages?\b", IN_CHAT],
    "read again when the page is gone": [r"\bagain\b|\bre-?read", r"\bonly\b|\bunless\b", IN_CHAT],
    "read again when the file changed": [r"\bagain\b|\bre-?read", r"\bonly\b|\bunless\b", r"\bchanged?\b|\bmodified\b"],
    "current page first": [r"\bread\b", r"\b(current|open) page\b", r"\bfirst\b|\bonly\b"],
    "neighbouring pages only when needed": [
        r"\b(neighbou?ring|nearby|adjacent|surrounding|next|other|more) (pages?|ones?)\b",
        r"\bonly\b|\bunless\b",
        r"\bneed(s|ed)?\b|\brequires?\b",
    ],
    "selection alone when it is enough": [
        r"\bselection\b|\bselected text\b",
        r"\banswer\b",
        r"\benough\b|\bsuffic|\balone\b|\bwithout reading\b",
    ],
    "a message can hold an image": [r"\bimage\b", r"\b(may|can|sometimes)\b", r"\bpage\b", r"\bpart\b"],
    "the image line names it": [r"\bimage\b", r"\bline\b", r"\b(names?|says?|tells?|describes?|states?)\b"],
    "the user asks about the image": [r"\bimage\b", r"\bask(s|ed|ing)?\b|\bquestion\b", r"\babout\b"],
    "image alone when it is enough": [
        r"\bimage\b",
        r"\banswer\b",
        r"\benough\b|\bsuffic|\balone\b|\bwithout reading\b",
    ],
}


@pytest.mark.parametrize("rule", RULES)
def test_prompt_holds_the_rule(rule):
    found = [s for s in SENTENCES if all(re.search(word, s, re.IGNORECASE) for word in RULES[rule])]
    assert found, f"no sentence says: {rule}"


def test_citation_rule_is_unchanged():
    assert CITATION_RULE in TEXT


def test_prompt_still_limits_how_much_one_read_takes():
    assert re.search(r"\bpages parameter\b", TEXT)
    assert re.search(r"\bnever read a whole PDF\b", TEXT, re.IGNORECASE)


def test_prompt_stays_short():
    assert len(READER_PROMPT) <= MAX_CHARS
